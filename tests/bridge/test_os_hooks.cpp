// End to end on a synthetic module: resolve the call sites of the os.* functions, hook
// them, and run the functions. The CRT is replaced by fake functions in the import
// slots, so that every result can be told from the game's own.
#include <windows.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/os_time.hpp"
#include "mf3/bridge/sync_hook.hpp"
#include "mf3/core/cmd/api_cmd.hpp"
#include "os_image.hpp"

namespace {

using namespace mf3::test;
using mf3::bridge::activate_os_time;
using mf3::bridge::CivilTime;
using mf3::bridge::deactivate_os_time;
using mf3::bridge::os_time_counts;
using mf3::bridge::os_time_enter_callback;
using mf3::bridge::os_time_leave_callback;

constexpr std::uint64_t kRealClock = 777;
constexpr std::int64_t kRealTime = 1'700'000'000;
constexpr std::uint64_t kRealMktime = 424242;
constexpr std::uint64_t kCallerReturn = 0x140001234;
constexpr std::int64_t kJanuary2024 = 1704067200;

std::vector<std::string> g_log;
void record(const char* line) noexcept { g_log.emplace_back(line); }

// What the "CRT" saw.
std::string g_format;                    // strftime: the format it was given
const char* g_format_pointer = nullptr;  // ... and where it was
std::int64_t g_gmtime_input = 0;
CivilTime g_gm;
CivilTime g_local;
const char g_variable[] = "VALUE";

std::uint64_t fake_clock() { return kRealClock; }
std::uint64_t fake_time64(std::int64_t* out) {
  if (out != nullptr) *out = kRealTime;
  return static_cast<std::uint64_t>(kRealTime);
}
std::uint64_t fake_mktime64(CivilTime*) { return kRealMktime; }
std::uint64_t fake_strftime(char* buffer, std::size_t size, const char* format, const void*) {
  g_format_pointer = format;
  g_format = format;
  const std::size_t length = std::min(g_format.size(), size - 1);
  std::memcpy(buffer, format, length);
  buffer[length] = '\0';
  return length;
}
std::uint64_t fake_localtime64(const std::int64_t*) {
  g_local.year = 1;  // "local"
  return reinterpret_cast<std::uint64_t>(&g_local);
}
std::uint64_t fake_gmtime64(const std::int64_t* time) {
  g_gmtime_input = *time;
  g_gm.year = 2;  // "UTC"
  return reinterpret_cast<std::uint64_t>(&g_gm);
}
// The game's getenv wrapper: a std::string through a hidden pointer (rcx = result,
// rdx = the name). Here a non-empty "string": size 5 at +0x10.
struct FakeString {
  std::uint8_t buffer[16];
  std::uint64_t size;
  std::uint64_t capacity;
};
std::uint64_t fake_getenv(FakeString* result, const void*) {
  std::memset(result, 0xCD, sizeof *result);
  std::memcpy(result->buffer, g_variable, sizeof g_variable);
  result->size = sizeof g_variable - 1;
  result->capacity = 15;
  return reinterpret_cast<std::uint64_t>(result);
}

// A function that is one call: `sub rsp, 0x28`, optionally `xor ecx, ecx` (a null
// argument), nops up to the call instruction (already there), then `add rsp, 0x28; ret`.
// `entry` is where the function starts, `site` the call instruction of `length` bytes.
void frame(PeBuilder& pe, std::uint32_t entry, std::uint32_t site, std::uint32_t length,
           bool clear_rcx) {
  const std::uint32_t prologue[] = {0x48, 0x83, 0xEC, 0x28};
  std::uint32_t at = entry;
  for (const std::uint32_t byte : prologue) pe.put8(at++, byte);
  if (clear_rcx) {
    pe.put8(at++, 0x31);  // xor ecx, ecx
    pe.put8(at++, 0xC9);
  }
  while (at < site) pe.put8(at++, 0x90);
  at = site + length;
  for (const std::uint32_t byte : {0x48U, 0x83U, 0xC4U, 0x28U, 0xC3U}) pe.put8(at++, byte);
}

std::span<std::byte> executable_module() {
  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  PeBuilder pe;
  const auto slots = add_os_time(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  frame(pe, kOsClock, kClockSite, 6, false);
  frame(pe, kOsTime, kTimeInTimeSite, 6, true);
  frame(pe, kOsTime + 0x1C, kMktimeSite, 6, false);
  frame(pe, kOsDate, kTimeInDateSite, 6, true);
  frame(pe, kOsDate + 0x1C, kStrftimeSite, 6, false);
  frame(pe, kLocalTime, kLocalSite, 6, false);
  frame(pe, kOsGetenv, kGetenvSite, 5, false);
  frame(pe, kGetenvWrapper, kWrapperSite, 6, false);
  std::ranges::copy(pe.bytes(), memory);
  // The loader binds the imports.
  const auto bind = [&](std::uint32_t slot, auto* function) {
    const auto address = reinterpret_cast<std::uint64_t>(function);
    std::memcpy(memory + slot, &address, sizeof address);
  };
  bind(slots.clock, &fake_clock);
  bind(slots.time, &fake_time64);
  bind(slots.mktime, &fake_mktime64);
  bind(slots.strftime, &fake_strftime);
  bind(slots.localtime, &fake_localtime64);
  bind(slots.gmtime, &fake_gmtime64);
  bind(slots.getenv, &fake_getenv);
  return {memory, kImageSize};
}

struct Module {
  std::span<std::byte> image;

  template <class Fn>
  [[nodiscard]] Fn function(std::uint32_t rva) const {
    return reinterpret_cast<Fn>(image.data() + rva);
  }
  std::uint64_t clock() const { return function<std::uint64_t (*)()>(kOsClock)(); }
  std::uint64_t time() const { return function<std::uint64_t (*)()>(kOsTime)(); }
  std::uint64_t date_time() const { return function<std::uint64_t (*)()>(kOsDate)(); }
  std::uint64_t mktime(CivilTime* time) const {
    return function<std::uint64_t (*)(CivilTime*)>(kOsTime + 0x1C)(time);
  }
  std::uint64_t strftime(char* buffer, std::size_t size, const char* format) const {
    return function<std::uint64_t (*)(char*, std::size_t, const char*, const void*)>(
        kOsDate + 0x1C)(buffer, size, format, nullptr);
  }
  std::uint64_t local_time(const std::int64_t* time) const {
    return function<std::uint64_t (*)(const std::int64_t*)>(kLocalTime)(time);
  }
  std::uint64_t getenv(FakeString* result) const {
    return function<std::uint64_t (*)(FakeString*, const void*)>(kOsGetenv)(result, "NAME");
  }
  // os.getenv(key) as the game's wrapper is called: the name and the result are
  // std::string objects (here the MSVC layout). Returns the text of the result and
  // whether the call was answered by a hook (an empty or an IPC answer) or by the fake.
  struct Answer {
    std::string text;
    bool from_fake = false;
  };
  Answer getenv_arg(const std::string& key) const {
    FakeString name{};
    if (key.size() <= 15) {
      std::memcpy(name.buffer, key.c_str(), key.size() + 1);
      name.capacity = 15;
    } else {
      const auto pointer = reinterpret_cast<std::uint64_t>(key.c_str());
      std::memcpy(name.buffer, &pointer, sizeof pointer);
      name.capacity = key.size();
    }
    name.size = key.size();
    FakeString result;
    std::memset(&result, 0xCD, sizeof result);
    const auto returned =
        function<std::uint64_t (*)(FakeString*, const void*)>(kOsGetenv)(&result, &name);
    REQUIRE(returned == reinterpret_cast<std::uint64_t>(&result));
    Answer answer;
    if (result.capacity <= 15) {
      answer.text.assign(reinterpret_cast<const char*>(result.buffer), result.size);
    } else {
      std::uint64_t pointer = 0;
      std::memcpy(&pointer, result.buffer, sizeof pointer);
      const auto* data = reinterpret_cast<const char*>(pointer);
      answer.text.assign(data, result.size);
      if (result.capacity + 1 >= 4096) {  // over-aligned by hand: the block is before it
        void* block = nullptr;
        std::memcpy(&block, data - sizeof(void*), sizeof(void*));
        HeapFree(GetProcessHeap(), 0, block);
      } else {
        HeapFree(GetProcessHeap(), 0, const_cast<char*>(data));
      }
    }
    answer.from_fake = (answer.text == g_variable);
    return answer;
  }
};

}  // namespace

TEST_CASE("a module without the os table is left alone", "[os_hooks]") {
  deactivate_os_time();
  PeBuilder pe;
  const auto build = mf3::bridge::read_build_fingerprint(pe.bytes());
  REQUIRE(build);
  g_log.clear();

  const auto result = activate_os_time(pe.bytes(), record, *build);

  REQUIRE_FALSE(result);
  REQUIRE(g_log.size() == 1);
  CHECK(g_log.front().find("os time DISABLED") != std::string::npos);
  CHECK(g_log.front().find("os library table") != std::string::npos);
}

TEST_CASE("another game build is refused and nothing is hooked", "[os_hooks]") {
  deactivate_os_time();
  const Module module{executable_module()};
  g_log.clear();

  REQUIRE_FALSE(activate_os_time(module.image, record));  // the build of the real game

  REQUIRE(g_log.size() == 1);
  CHECK(g_log.front().find("game build") != std::string::npos);
  CHECK(module.clock() == kRealClock);
}

TEST_CASE("an unbound _gmtime64 import is refused", "[os_hooks]") {
  deactivate_os_time();
  const Module module{executable_module()};
  const auto build = mf3::bridge::read_build_fingerprint(module.image);
  REQUIRE(build);
  const std::uint64_t unbound = 0x3240;  // a name RVA, as before the loader binds it
  std::memcpy(module.image.data() + kIatSlot + 8 * 5, &unbound, sizeof unbound);
  g_log.clear();

  REQUIRE_FALSE(activate_os_time(module.image, record, *build));

  CHECK(g_log.back().find("_gmtime64 import is not bound") != std::string::npos);
  CHECK(module.clock() == kRealClock);
}

TEST_CASE("the hooks replace the calls inside script callbacks and nothing else", "[os_hooks]") {
  deactivate_os_time();
  const Module module{executable_module()};
  const auto build = mf3::bridge::read_build_fingerprint(module.image);
  REQUIRE(build);
  g_log.clear();

  const auto targets = activate_os_time(module.image, record, *build);

  INFO((g_log.empty() ? "" : g_log.back()));
  REQUIRE(targets);
  CHECK(g_log.back().find("os time ACTIVE") != std::string::npos);
  // A second activation would hook the hooks: refused.
  REQUIRE_FALSE(activate_os_time(module.image, record, *build));

  // The frame of a script callback: the slot stands for where its return address is.
  volatile std::uint64_t slot = kCallerReturn;
  const auto frame_address = reinterpret_cast<std::uint64_t>(&slot);
  constexpr std::uint64_t kCounter = 2000;  // 100 seconds of game time

  SECTION("outside a callback the game's own functions run") {
    const auto before = os_time_counts();
    CHECK(module.clock() == kRealClock);
    CHECK(module.time() == static_cast<std::uint64_t>(kRealTime));
    CHECK(module.date_time() == static_cast<std::uint64_t>(kRealTime));
    CivilTime time;
    CHECK(module.mktime(&time) == kRealMktime);
    FakeString outside_result{};
    CHECK(module.getenv(&outside_result) == reinterpret_cast<std::uint64_t>(&outside_result));
    CHECK(outside_result.size == 5);
    const std::int64_t now = 5;
    CHECK(module.local_time(&now) == reinterpret_cast<std::uint64_t>(&g_local));
    const auto after = os_time_counts();
    CHECK(after.outside - before.outside == 6);
    CHECK(after.clock == before.clock);
  }

  SECTION("inside a callback the values come from the simulation counter") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    const auto before = os_time_counts();

    CHECK(module.clock() == static_cast<std::uint64_t>(mf3::bridge::game_clock_ticks(kCounter)));
    CHECK(module.time() == static_cast<std::uint64_t>(mf3::bridge::game_unix_time(kCounter)));
    CHECK(module.date_time() == static_cast<std::uint64_t>(mf3::bridge::game_unix_time(kCounter)));
    // os.getenv: an empty std::string is written to the hidden result (Lua: nil).
    FakeString inside_result;
    std::memset(&inside_result, 0xCD, sizeof inside_result);
    CHECK(module.getenv(&inside_result) == reinterpret_cast<std::uint64_t>(&inside_result));
    CHECK(inside_result.size == 0);
    CHECK(inside_result.capacity == 15);
    CHECK(inside_result.buffer[0] == 0);

    // os.time{...}: read as UTC and normalized in the table's memory.
    CivilTime table{.sec = 0, .min = 0, .hour = 12, .mday = 32, .mon = 0, .year = 124};
    const std::int64_t expected = kJanuary2024 + 31 * 86400 + 12 * 3600;
    CHECK(module.mktime(&table) == static_cast<std::uint64_t>(expected));
    CHECK(table.mday == 1);
    CHECK(table.mon == 1);
    CHECK(table.year == 124);
    CHECK(table.wday == 4);  // Thursday
    CHECK(table.isdst == 0);
    CivilTime invalid{.year = 50};  // before 1970: -1, the fields stay
    CHECK(module.mktime(&invalid) == static_cast<std::uint64_t>(-1));
    CHECK(invalid.year == 50);

    // os.date without "!": the calendar is UTC (the fake gmtime ran, not localtime).
    const std::int64_t now = 123456;
    CHECK(module.local_time(&now) == reinterpret_cast<std::uint64_t>(&g_gm));
    CHECK(g_gmtime_input == now);

    // os.date formats: the zone is pinned, the rest is as it was.
    std::array<char, 64> buffer{};
    const char* with_zone = "%Y-%m-%d %H:%M:%S %Z";
    CHECK(module.strftime(buffer.data(), buffer.size(), with_zone) == 21);
    CHECK(g_format == "%Y-%m-%d %H:%M:%S UTC");
    const char* with_offset = "%z";
    module.strftime(buffer.data(), buffer.size(), with_offset);
    CHECK(g_format == "+0000");
    const char* plain = "%H:%M";
    module.strftime(buffer.data(), buffer.size(), plain);
    CHECK(g_format == "%H:%M");
    CHECK(g_format_pointer == plain);  // not even copied

    const auto after = os_time_counts();
    CHECK(after.clock - before.clock == 1);
    CHECK(after.time - before.time == 2);
    CHECK(after.mktime - before.mktime == 2);
    CHECK(after.local - before.local == 1);
    CHECK(after.getenv - before.getenv == 1);
    CHECK(after.zone - before.zone == 2);
    CHECK(after.outside == before.outside);
    CHECK(after.failed == before.failed);
    os_time_leave_callback();
  }

  SECTION("the same counter gives the same values every time") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    const auto first = module.time();
    const auto clock = module.clock();
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    CHECK(module.time() == first);
    CHECK(module.clock() == clock);
    os_time_enter_callback(kCounter + 20, frame_address, kCallerReturn);  // one more second
    CHECK(module.time() == first + 1);
    CHECK(module.clock() == clock + 1000);
    os_time_leave_callback();
  }

  SECTION("after the callback the functions are the game's own again") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    REQUIRE(module.clock() != kRealClock);

    os_time_leave_callback();

    CHECK(module.clock() == kRealClock);
    FakeString after_result{};
    CHECK(module.getenv(&after_result) == reinterpret_cast<std::uint64_t>(&after_result));
    CHECK(after_result.size == 5);
  }

  SECTION("a callback that has returned is not live") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    slot = 0x14000BEEF;  // the slot was overwritten by another call

    CHECK(module.clock() == kRealClock);
  }

  SECTION("the innermost live callback of nested ones gives the counter") {
    volatile std::uint64_t outer = kCallerReturn;
    volatile std::uint64_t inner = kCallerReturn;
    os_time_enter_callback(1000, reinterpret_cast<std::uint64_t>(&outer), kCallerReturn);
    os_time_enter_callback(3000, reinterpret_cast<std::uint64_t>(&inner), kCallerReturn);
    CHECK(module.time() == static_cast<std::uint64_t>(mf3::bridge::game_unix_time(3000)));

    inner = 0;  // the inner callback has returned, the outer one still runs
    CHECK(module.time() == static_cast<std::uint64_t>(mf3::bridge::game_unix_time(1000)));
    os_time_leave_callback();
  }

  SECTION("another thread is not in a callback") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    std::uint64_t seen = 0;
    std::thread other([&] { seen = module.clock(); });
    other.join();

    CHECK(seen == kRealClock);
    CHECK(module.clock() != kRealClock);
    os_time_leave_callback();
  }

  SECTION("deactivated hooks leave the game's own functions") {
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    deactivate_os_time();

    CHECK(module.clock() == kRealClock);
    CHECK(module.time() == static_cast<std::uint64_t>(kRealTime));
    os_time_leave_callback();
    // ... and a new activation works.
    REQUIRE(activate_os_time(module.image, record, *build));
    os_time_enter_callback(kCounter, frame_address, kCallerReturn);
    CHECK(module.clock() != kRealClock);
    os_time_leave_callback();
  }

  deactivate_os_time();
}

TEST_CASE("os.getenv IPC works standalone and coexists cleanly with reseed os_hooks",
          "[os_hooks][lua_bridge]") {
  mf3::bridge::deactivate_lua_bridge();
  deactivate_os_time();
  const Module module{executable_module()};
  const auto build = mf3::bridge::read_build_fingerprint(module.image);
  REQUIRE(build);
  g_log.clear();

  // Standalone (reseed=0, lua_bridge=1): IPC works, normal getenv still hits CRT.
  REQUIRE(mf3::bridge::activate_lua_bridge(module.image, record, *build).has_value());
  REQUIRE(mf3::bridge::active_lua_bridge() != nullptr);

  const std::string ping_req = mf3::bridge::wrap_lua_ipc_request(
      "cmd.ping:" + std::to_string(mf3::core::kApiCmdCodecVersion) + ":abcdef01");
  CHECK(module.getenv_arg(ping_req).text == "OK:bridge_v1:0");
  CHECK(module.getenv_arg("PATH").from_fake);

  // Coexistence with PR 19 activate_os_time (reseed=1 + lua_bridge=1):
  // inside a script callback, "PATH" returns nil (an empty string), while framed IPC STILL
  // answers!
  REQUIRE(activate_os_time(module.image, record, *build).has_value());
  volatile std::uint64_t slot = kCallerReturn;
  os_time_enter_callback(1000, reinterpret_cast<std::uint64_t>(&slot), kCallerReturn);
  CHECK(module.getenv_arg("PATH").text.empty());
  const auto status_req = mf3::bridge::wrap_lua_ipc_request("cmd.status");
  CHECK(module.getenv_arg(status_req).text.starts_with("OK:pending=0"));
  os_time_leave_callback();

  deactivate_os_time();
  mf3::bridge::deactivate_lua_bridge();
  CHECK(mf3::bridge::active_lua_bridge() == nullptr);

  // Reverse order (reseed=1 activates os_hooks first, then lua_bridge=1 reuses its os.getenv site).
  REQUIRE(activate_os_time(module.image, record, *build).has_value());
  REQUIRE(mf3::bridge::activate_lua_bridge(module.image, record, *build).has_value());
  os_time_enter_callback(2000, reinterpret_cast<std::uint64_t>(&slot), kCallerReturn);
  CHECK(module.getenv_arg("PATH").text.empty());
  CHECK(module.getenv_arg(ping_req).text == "OK:bridge_v1:0");
  os_time_leave_callback();

  mf3::bridge::deactivate_lua_bridge();
  deactivate_os_time();
}

TEST_CASE("os.getenv IPC answers of any length reach the game's std::string intact",
          "[os_hooks][lua_bridge][ipc]") {
  mf3::bridge::deactivate_lua_bridge();
  mf3::bridge::unregister_os_getenv_ipc_route("echo.");
  mf3::bridge::deactivate_os_getenv_ipc();
  deactivate_os_time();

  const Module module{executable_module()};
  const auto build = mf3::bridge::read_build_fingerprint(module.image);
  REQUIRE(build);
  g_log.clear();

  REQUIRE(mf3::bridge::activate_os_getenv_ipc(module.image, record, *build).has_value());
  mf3::bridge::register_os_getenv_ipc_route(
      "echo.", [](std::string_view body, std::uint32_t) -> std::string {
        // "echo.<count>" answers with that many characters.
        const auto digits = body.substr(5);
        std::size_t count = 0;
        for (const char c : digits) count = count * 10 + static_cast<std::size_t>(c - '0');
        return std::string(count, 'x');
      });

  for (const std::size_t count : {0U, 1U, 15U, 16U, 100U, 4094U, 4095U, 4096U, 20000U}) {
    const std::string request = mf3::bridge::wrap_lua_ipc_request("echo." + std::to_string(count));
    CAPTURE(count);
    CHECK(module.getenv_arg(request).text == std::string(count, 'x'));
  }

  mf3::bridge::unregister_os_getenv_ipc_route("echo.");
  mf3::bridge::deactivate_os_getenv_ipc();
}

TEST_CASE(
    "shared os.getenv dispatcher serves cmd. and resync. alongside reseed without double hooks",
    "[os_hooks][lua_bridge][ipc]") {
  mf3::bridge::deactivate_lua_bridge();
  mf3::bridge::unregister_os_getenv_ipc_route("resync.");
  mf3::bridge::deactivate_os_getenv_ipc();
  deactivate_os_time();

  const Module module{executable_module()};
  const auto build = mf3::bridge::read_build_fingerprint(module.image);
  REQUIRE(build);
  g_log.clear();

  // Activate all three: reseed (os_time), lua_bridge (cmd.), and a second IPC route (resync.).
  REQUIRE(activate_os_time(module.image, record, *build).has_value());
  REQUIRE(mf3::bridge::activate_lua_bridge(module.image, record, *build).has_value());
  REQUIRE(mf3::bridge::activate_os_getenv_ipc(module.image, record, *build).has_value());
  mf3::bridge::register_os_getenv_ipc_route(
      "resync.", [](std::string_view body, std::uint32_t) -> std::string {
        return "RESYNC_OK:" + std::string(body);
      });
  CHECK(mf3::bridge::os_getenv_ipc_route_count() == 2);

  volatile std::uint64_t slot = kCallerReturn;
  os_time_enter_callback(1500, reinterpret_cast<std::uint64_t>(&slot), kCallerReturn);
  CHECK(module.getenv_arg("PATH").text.empty());

  const std::string cmd_req = mf3::bridge::wrap_lua_ipc_request("cmd.status");
  CHECK(module.getenv_arg(cmd_req).text.starts_with("OK:pending=0"));

  const std::string resync_req = mf3::bridge::wrap_lua_ipc_request("resync.hello");
  CHECK(module.getenv_arg(resync_req).text == "RESYNC_OK:resync.hello");
  os_time_leave_callback();

  // Deactivating reseed keeps the shared os.getenv hook alive for cmd. and resync.
  deactivate_os_time();
  CHECK(module.getenv_arg("PATH").from_fake);
  CHECK(module.getenv_arg(cmd_req).text.starts_with("OK:pending=0"));
  CHECK(module.getenv_arg(resync_req).text == "RESYNC_OK:resync.hello");

  // Deactivating lua_bridge keeps the shared os.getenv hook alive while resync. is registered.
  mf3::bridge::deactivate_lua_bridge();
  CHECK(mf3::bridge::os_getenv_ipc_route_count() == 1);
  CHECK(module.getenv_arg(resync_req).text == "RESYNC_OK:resync.hello");

  // Removing the last route cleanly removes the os.getenv hook.
  mf3::bridge::unregister_os_getenv_ipc_route("resync.");
  mf3::bridge::deactivate_os_getenv_ipc();
  CHECK(mf3::bridge::os_getenv_ipc_route_count() == 0);
  CHECK(module.getenv_arg("PATH").from_fake);
}
