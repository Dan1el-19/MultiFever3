// Windows-only tests for activate_resync_bridge fail-closed behavior, BCrypt integration,
// and 3-way coexistence on os_hooks's single shared os.getenv MidHook with PR 19 (reseed)
// and PR 25 (lua_bridge).

#include <windows.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/resync_bridge.hpp"
#include "mf3/bridge/sync_hook.hpp"
#include "os_image.hpp"
#include "pe_builder.hpp"

using namespace mf3::bridge;
using namespace mf3::test;

namespace {

constexpr std::uint64_t kCallerReturn = 0x140001234ULL;
const char g_variable[] = "VALUE";

std::vector<std::string>& log_lines() {
  static std::vector<std::string> lines;
  return lines;
}

void capture_log(const char* line) noexcept {
  try {
    log_lines().emplace_back(line);
  } catch (...) {  // NOLINT: test helper
  }
}

std::uint64_t fake_clock() { return 777; }
std::uint64_t fake_time64(std::int64_t* out) {
  if (out != nullptr) *out = 1'700'000'000;
  return 1'700'000'000;
}
std::uint64_t fake_mktime64(void*) { return 42; }
std::uint64_t fake_strftime(char*, std::size_t, const char*, const void*) { return 0; }
std::uint64_t fake_localtime64(const std::int64_t*) {
  static std::array<std::int32_t, 9> tm{};
  return reinterpret_cast<std::uint64_t>(tm.data());
}
std::uint64_t fake_gmtime64(const std::int64_t*) {
  static std::array<std::int32_t, 9> tm{};
  return reinterpret_cast<std::uint64_t>(tm.data());
}
std::uint64_t fake_getenv(const char*) { return reinterpret_cast<std::uint64_t>(g_variable); }

void frame(PeBuilder& pe, std::uint32_t entry, std::uint32_t site, std::uint32_t length,
           bool clear_rcx) {
  const std::uint32_t prologue[] = {0x48, 0x83, 0xEC, 0x28};
  std::uint32_t at = entry;
  for (const std::uint32_t byte : prologue) pe.put8(at++, byte);
  if (clear_rcx) {
    pe.put8(at++, 0x31);
    pe.put8(at++, 0xC9);
  }
  while (at < site) pe.put8(at++, 0x90);
  at = site + length;
  for (const std::uint32_t byte : {0x48U, 0x83U, 0xC4U, 0x28U, 0xC3U}) pe.put8(at++, byte);
}

std::span<std::byte> make_executable_os_image() {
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
  const auto bind = [&](std::uint32_t slot, auto* fn) {
    const auto address = reinterpret_cast<std::uint64_t>(fn);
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

}  // namespace

TEST_CASE("activate_resync_bridge fails closed on wrong game build and keeps pointers null",
          "[bridge][resync_bridge]") {
  deactivate_resync_bridge();
  deactivate_lua_bridge();
  deactivate_os_time();
  log_lines().clear();

  PeBuilder pe("getenv");
  const auto res = activate_resync_bridge(pe.bytes(), capture_log);
  CHECK_FALSE(res.has_value());
  CHECK(active_save_provider() == nullptr);
  CHECK(active_resync_sha256() == nullptr);
  CHECK(active_save_bridge_channel() == nullptr);
  REQUIRE_FALSE(log_lines().empty());
  CHECK(log_lines().back().find("resync provider DISABLED:") != std::string::npos);
}

TEST_CASE("resync_bridge shares single os.getenv hook cleanly with reseed and lua_bridge",
          "[bridge][resync_bridge][os_hooks]") {
  deactivate_resync_bridge();
  deactivate_lua_bridge();
  deactivate_os_time();
  log_lines().clear();

  const auto image = make_executable_os_image();
  const auto build = read_build_fingerprint(image);
  REQUIRE(build.has_value());

  const std::filesystem::path save_dir =
      std::filesystem::temp_directory_path() / "mf3_resync_bridge_coexist_test";
  std::error_code ec;
  std::filesystem::remove_all(save_dir, ec);

  // Activate all three: reseed (PR 19) + lua_bridge (PR 25) + resync_bridge (PR 24).
  REQUIRE(activate_os_time(image, capture_log, *build).has_value());
  REQUIRE(activate_lua_bridge(image, capture_log, *build).has_value());
  REQUIRE(activate_resync_bridge(image, capture_log, *build, save_dir).has_value());

  REQUIRE(active_save_provider() != nullptr);
  REQUIRE(active_resync_sha256() != nullptr);
  REQUIRE(active_save_bridge_channel() != nullptr);
  CHECK(os_getenv_ipc_route_count() == 2);

  const auto call_getenv = [&](const char* arg) -> std::uint64_t {
    return reinterpret_cast<std::uint64_t (*)(const char*)>(image.data() + kOsGetenv)(arg);
  };

  // Inside a script callback: normal getenv returns 0 (PR 19), while BOTH cmd. and resync. work!
  volatile std::uint64_t slot = kCallerReturn;
  os_time_enter_callback(1200, reinterpret_cast<std::uint64_t>(&slot), kCallerReturn);
  CHECK(call_getenv("PATH") == 0);

  const std::string cmd_req = wrap_lua_ipc_request("cmd.status");
  const auto cmd_ptr = call_getenv(cmd_req.c_str());
  REQUIRE(cmd_ptr != 0);
  CHECK(std::string(reinterpret_cast<const char*>(cmd_ptr)).starts_with("OK:pending=0"));

  const std::string hello_req = wrap_lua_ipc_request("resync.hello");
  const auto hello_ptr = call_getenv(hello_req.c_str());
  REQUIRE(hello_ptr != 0);
  CHECK(std::string(reinterpret_cast<const char*>(hello_ptr)) == "OK:1");
  CHECK(active_save_bridge_channel()->lua_generation() == 1);
  os_time_leave_callback();

  // Deactivating reseed and lua_bridge leaves resync_bridge active on the shared hook.
  deactivate_os_time();
  deactivate_lua_bridge();
  CHECK(os_getenv_ipc_route_count() == 1);
  CHECK(call_getenv("PATH") == reinterpret_cast<std::uint64_t>(g_variable));
  const auto poll_req = wrap_lua_ipc_request("resync.poll:1");
  const auto poll_ptr = call_getenv(poll_req.c_str());
  REQUIRE(poll_ptr != 0);
  CHECK(std::string(reinterpret_cast<const char*>(poll_ptr)) == "NONE");

  // Final cleanup removes the shared os.getenv hook cleanly.
  deactivate_resync_bridge();
  CHECK(os_getenv_ipc_route_count() == 0);
  CHECK(active_save_provider() == nullptr);
  CHECK(call_getenv("PATH") == reinterpret_cast<std::uint64_t>(g_variable));

  std::filesystem::remove_all(save_dir, ec);
}
