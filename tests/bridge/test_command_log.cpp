// End to end on a synthetic module: resolve Add, hook it, call it, read the log.
#include <windows.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "command_list_image.hpp"
#include "mf3/bridge/command_capture.hpp"
#include "mf3/bridge/command_log.hpp"
#include "mf3/bridge/reseed.hpp"
#include "os_image.hpp"
#include "script_image.hpp"

namespace {

using namespace mf3::test;
using mf3::bridge::activate_command_log;
using mf3::bridge::flush_command_log;
using mf3::bridge::ReseedTargets;

std::vector<std::string> g_status;
void status(const char* line) noexcept { g_status.emplace_back(line); }

std::mutex g_sink_mutex;
std::string g_output;
void sink(std::string_view block) noexcept {
  const std::lock_guard lock(g_sink_mutex);
  g_output += block;
}

std::size_t occurrences(const std::string& text, std::string_view what) {
  std::size_t count = 0;
  for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++count;
  return count;
}

// The GameTime component the fake getter hands out: tickCount @0x3C, updateCount @0x40.
alignas(16) std::array<std::byte, mf3::bridge::kGameTimeSize> g_component{};
// The engines of four worlds that follow each other in one process. A world that is gone
// leaves freed memory behind, so the getter must never be handed its engine again.
alignas(16) std::array<std::byte, 0x80> g_engine{};
alignas(16) std::array<std::byte, 0x80> g_engine_b{};
alignas(16) std::array<std::byte, 0x80> g_engine_c{};
alignas(16) std::array<std::byte, 0x80> g_engine_d{};

// Every call of the component getter: which engine and entity the bridge passed.
struct GetterCall {
  std::uint64_t engine;
  std::uint32_t entity;
  bool operator==(const GetterCall&) const = default;
};
std::vector<GetterCall> g_getter_calls;
bool g_getter_faults = false;  // the getter ends in an access violation

std::uint64_t component_getter(std::uint64_t engine, std::uint32_t entity) {
  g_getter_calls.push_back({engine, entity});
  if (g_getter_faults) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
  return reinterpret_cast<std::uint64_t>(g_component.data());
}

GetterCall call_with(const std::array<std::byte, 0x80>& engine, std::uint32_t entity) {
  return {reinterpret_cast<std::uint64_t>(engine.data()), entity};
}

void set_counters(std::int32_t ticks, std::int32_t updates) {
  std::memcpy(g_component.data() + mf3::bridge::kGameTimeTicksOffset, &ticks, sizeof ticks);
  std::memcpy(g_component.data() + mf3::bridge::kGameTimeUpdatesOffset, &updates, sizeof updates);
}

// An executable copy whose Add is real code: `mov rax, rdx; ret` after some nops,
// like the real function returning its result buffer.
std::span<std::byte> executable_module() {
  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  PeBuilder pe;
  add_command_list(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  add_scripts(pe);
  add_reseed(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  add_game_time(pe);
  const auto os_slots = add_os_time(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  // The script functions are real code too: seven nops and a return.
  for (const std::uint32_t function : {kUpdate, kRunner, kInstaller}) {
    for (std::uint32_t i = 0; i < 7; ++i) pe.put8(function + i, 0x90);
    pe.put8(function + 7, 0xC3);
  }
  // The closures of math.random and math.randomseed: sixteen nops and a return.
  for (const std::uint32_t function : {kRandomCall, kSeedCall}) {
    for (std::uint32_t i = 0; i < 16; ++i) pe.put8(function + i, 0x90);
    pe.put8(function + 16, 0xC3);
  }
  // The script callbacks begin with the lea that the resolver looks for (seven
  // bytes) and return right after it.
  for (std::uint32_t i = 0; i < ReseedTargets::kExpectedCallbacks; ++i) {
    pe.put8(kFirstCallback + kCallbackSize * i + 7, 0xC3);
  }
  // CGameTime::GameTimeChanged begins with the lea of the resolver and returns right
  // after it. The component getter is `mov rax, <component_getter>; jmp rax`.
  pe.put8(kChanged + 7, 0xC3);
  pe.put8(kComponentGetter, 0x48);
  pe.put8(kComponentGetter + 1, 0xB8);
  pe.put64(kComponentGetter + 2, reinterpret_cast<std::uint64_t>(&component_getter));
  pe.put8(kComponentGetter + 10, 0xFF);
  pe.put8(kComponentGetter + 11, 0xE0);
  std::uint32_t at = kAdd;
  for (int i = 0; i < 16; ++i) pe.put8(at++, 0x90);
  for (const std::uint32_t byte : {0x48U, 0x89U, 0xD0U, 0xC3U}) pe.put8(at++, byte);
  std::ranges::copy(pe.bytes(), memory);
  // The loader binds the imports: the reseeding wants a real `_gmtime64` to be there (the
  // os.* hooks of the module are not run in this test, see test_os_hooks.cpp).
  const auto gmtime = reinterpret_cast<std::uint64_t>(&executable_module);
  std::memcpy(memory + os_slots.gmtime, &gmtime, sizeof gmtime);
  return {memory, kImageSize};
}

using AddFn = void* (*)(void*, void*, void*, void*, void*);
// The script runner takes eight arguments, the last four on the stack.
using RunnerFn = void (*)(void*, void*, void*, void*, std::uint64_t, const void*, void*, void*);
using VoidFn = void (*)(void*);
using UpdateFn = void (*)(void*, void*);

}  // namespace

TEST_CASE("calls of Add are logged and passed through unchanged", "[command_log]") {
  const auto module = executable_module();
  g_status.clear();
  const auto targets = activate_command_log(module, status, sink);
  REQUIRE(targets);
  REQUIRE(targets->add_rva == kAdd);
  REQUIRE(g_status.back().find("command log active") != std::string::npos);

  std::vector<std::byte> data(mf3::bridge::kCommandDataSize);
  data[mf3::bridge::kCommandTypeOffset] = std::byte{12};
  std::array<std::byte, mf3::bridge::kCommandSize> command{};
  const void* data_pointer = data.data();
  std::memcpy(command.data(), &data_pointer, sizeof data_pointer);
  std::array<std::byte, 0x40> callback{};
  std::array<std::uint64_t, 2> progress{0xABCD, 0};
  int result = 0;
  const volatile AddFn add = reinterpret_cast<AddFn>(module.data() + kAdd);
  const auto command_before = command;

  for (int i = 0; i < 5; ++i) {
    REQUIRE(add(&result, &result, command.data(), callback.data(), progress.data()) == &result);
  }
  flush_command_log();

  {
    const std::lock_guard lock(g_sink_mutex);
    CHECK(command == command_before);
    CHECK(occurrences(g_output, "add seq=") == 3);
    CHECK(occurrences(g_output, " type=12 sample=3/3") == 1);
    CHECK(occurrences(g_output, "progress 0xabcd 0x0") == 3);
    CHECK(g_output.find("count caller=0xffffffff type=12 n=5") != std::string::npos);
    CHECK(g_output.find("counts total=5 keys=1 dropped=0") != std::string::npos);
  }
  // A second activation would hook the hook: refused.
  REQUIRE_FALSE(activate_command_log(module, status, sink));

  SECTION("the script hooks log threads, scripts and Lua states") {
    {
      const std::lock_guard lock(g_sink_mutex);
      g_output.clear();
    }
    g_status.clear();
    const auto scripts = mf3::bridge::activate_script_log(module, status);
    REQUIRE(scripts);
    REQUIRE(scripts->script_update_rva == kRunner);
    REQUIRE(g_status.back().find("script log active") != std::string::npos);

    // A resource name: two std::string, "ui/script" inline and an empty second one.
    std::array<std::byte, 0x40> name{};
    std::memcpy(name.data(), "ui/script", 9);
    name[0x10] = std::byte{9};
    name[0x18] = std::byte{15};
    name[0x38] = std::byte{15};
    const volatile RunnerFn runner = reinterpret_cast<RunnerFn>(module.data() + kRunner);
    const volatile UpdateFn update = reinterpret_cast<UpdateFn>(module.data() + kUpdate);
    const volatile VoidFn install = reinterpret_cast<VoidFn>(module.data() + kInstaller);
    std::array<std::byte, 8> wrapper{};  // its first qword is the Lua state
    for (int i = 0; i < 3; ++i)
      runner(nullptr, nullptr, nullptr, nullptr, 7, name.data(), nullptr, nullptr);
    update(nullptr, nullptr);
    install(wrapper.data());
    flush_command_log();

    const std::string thread = "tid=" + std::to_string(GetCurrentThreadId());
    {
      const std::lock_guard lock(g_sink_mutex);
      CHECK(g_output.find("script first " + thread + " id=7 name=ui/script | ") !=
            std::string::npos);
      CHECK(g_output.find("scriptcount " + thread + " id=7 n=3") != std::string::npos);
      CHECK(g_output.find("update first " + thread) != std::string::npos);
      CHECK(g_output.find("updates total=1 switches=1") != std::string::npos);
      CHECK(g_output.find("luastate " + thread) != std::string::npos);
    }
    REQUIRE_FALSE(mf3::bridge::activate_script_log(module, status));

    // The reseeding. Another game build: refused, nothing hooked.
    g_status.clear();
    REQUIRE_FALSE(mf3::bridge::activate_reseed(module, status, *scripts, 0));
    REQUIRE(g_status.size() == 1);
    CHECK(g_status.front().find("reseed DISABLED") != std::string::npos);

    const auto build = mf3::bridge::read_build_fingerprint(module);
    REQUIRE(build);

    // Without the game's own counter nothing is hooked (no fallback): the string
    // of GameTimeChanged is gone, so the target does not resolve.
    REQUIRE_FALSE(mf3::bridge::set_reseed_world_nonce(1));  // not active yet
    auto* const changed_text = reinterpret_cast<char*>(module.data() + kChangedString);
    *changed_text = 'X';
    g_status.clear();
    REQUIRE_FALSE(mf3::bridge::activate_reseed(module, status, *scripts, 0, *build));
    REQUIRE(g_status.size() == 1);
    CHECK(g_status.front().find("reseed DISABLED") != std::string::npos);
    CHECK(g_status.front().find("GameTimeChanged string") != std::string::npos);
    *changed_text = 'C';
    REQUIRE_FALSE(mf3::bridge::set_reseed_world_nonce(1));  // still nothing hooked

    g_status.clear();
    const auto reseed = mf3::bridge::activate_reseed(module, status, *scripts, 0, *build);
    INFO(g_status.back());
    REQUIRE(reseed);
    CHECK(reseed->callback_count == ReseedTargets::kExpectedCallbacks);
    CHECK(g_status.back().find("reseed ACTIVE") != std::string::npos);
    CHECK(g_status[g_status.size() - 2].find("os time ACTIVE") != std::string::npos);
    CHECK(g_status.back().find("counter=GameTime.updateCount") != std::string::npos);
    REQUIRE_FALSE(mf3::bridge::activate_reseed(module, status, *scripts, 0, *build));

    // A callback announces a seed, but it has returned when the generator is
    // drawn from: the seed is stale and the generator stays as it was.
    std::array<std::byte, 0x40> reference{};
    std::memcpy(reference.data(), "mod", 3);
    reference[0x10] = std::byte{3};
    reference[0x18] = std::byte{15};
    reference[0x38] = std::byte{15};
    const std::array<std::uint64_t, 2> arguments{0,
                                                 reinterpret_cast<std::uint64_t>(reference.data())};
    std::vector<std::byte> generator(mf3::bridge::kMtObjectSize);
    const std::uint32_t word = 0x12345678;
    std::memcpy(generator.data(), &word, sizeof word);
    const std::uint64_t position = 5;
    std::memcpy(generator.data() + mf3::bridge::kMtIndexOffset, &position, sizeof position);
    const std::array<std::uint64_t, 2> closure{0,
                                               reinterpret_cast<std::uint64_t>(generator.data())};
    const auto before = generator;
    const volatile VoidFn script_callback =
        reinterpret_cast<VoidFn>(module.data() + kFirstCallback);
    const volatile VoidFn random = reinterpret_cast<VoidFn>(module.data() + kRandomCall);
    const auto run_callback = [&] {
      script_callback(const_cast<std::uint64_t*>(arguments.data()));
    };
    const auto seed_text = [](std::uint64_t nonce, std::uint64_t counter) {
      std::array<char, 80> text{};
      std::snprintf(text.data(), text.size(), "counter=%llu seed=0x%08x ref=mod | ",
                    static_cast<unsigned long long>(counter),
                    mf3::bridge::reseed_value(nonce, "mod", "", counter));
      return std::string(text.data());
    };

    // The game's counter is not known yet (no script update has read it): no seed, no
    // substitute counter.
    set_counters(900, 850);
    run_callback();

    // A session sets the nonce; the entity is learned from GameTimeChanged (rcx is
    // the CGameTime, +0x10 points to the entity) and the engine from the update.
    REQUIRE(mf3::bridge::set_reseed_world_nonce(77));
    std::uint32_t entity = 5;
    std::array<std::uint64_t, 4> game_time{0, 0, reinterpret_cast<std::uint64_t>(&entity), 0};
    const volatile VoidFn changed = reinterpret_cast<VoidFn>(module.data() + kChanged);
    changed(game_time.data());
    update(nullptr, g_engine.data());
    // The update reads the counter with its own engine; a callback never calls the
    // getter, because it cannot know whether that engine still exists.
    g_getter_calls.clear();
    run_callback();  // seeded with updateCount 850 and nonce 77
    CHECK(g_getter_calls.empty());
    random(const_cast<std::uint64_t*>(closure.data()));  // the callback has returned: stale
    random(const_cast<std::uint64_t*>(closure.data()));  // nothing pending any more

    set_counters(10, 20);  // more updates than ticks: cannot be right
    update(nullptr, g_engine.data());
    run_callback();

    // The session loads the world again: a new nonce; the counter and the entity of
    // the old world are void until GameTimeChanged and an update have run.
    REQUIRE(mf3::bridge::set_reseed_world_nonce(78));
    set_counters(950, 900);
    run_callback();
    changed(game_time.data());
    run_callback();
    update(nullptr, g_engine.data());
    run_callback();  // seeded with updateCount 900 and nonce 78

    // Second world in the same process, without a session. Nothing tells the bridge
    // that the first one is gone (in-game crash of 2026-12-02: a callback during the
    // second load passed the first world's engine to the getter).
    g_getter_calls.clear();
    run_callback();  // before anything of the new world
    CHECK(g_getter_calls.empty());
    // GameTimeChanged of the new world, from another CGameTime, runs before its first
    // update.
    std::uint32_t entity_b = 9;
    std::array<std::uint64_t, 4> game_time_b{0, 0, reinterpret_cast<std::uint64_t>(&entity_b), 0};
    changed(game_time_b.data());
    run_callback();
    CHECK(g_getter_calls.empty());
    set_counters(60, 50);
    update(nullptr, g_engine_b.data());
    CHECK(g_getter_calls == std::vector{call_with(g_engine_b, 9)});
    run_callback();  // seeded with updateCount 50 and nonce 78

    // A new engine whose first update comes before its GameTimeChanged, while the old
    // world still reported after its last update: the old entity is not used.
    changed(game_time_b.data());
    g_getter_calls.clear();
    update(nullptr, g_engine_c.data());
    CHECK(g_getter_calls.empty());
    run_callback();
    std::uint32_t entity_c = 11;
    std::array<std::uint64_t, 4> game_time_c{0, 0, reinterpret_cast<std::uint64_t>(&entity_c), 0};
    changed(game_time_c.data());
    update(nullptr, g_engine_c.data());
    CHECK(g_getter_calls == std::vector{call_with(g_engine_c, 11)});

    // Resync reloads the save in the same process: set_reseed_world_nonce, then the
    // new world reports its entity before its first update.
    REQUIRE(mf3::bridge::set_reseed_world_nonce(79));
    g_getter_calls.clear();
    std::uint32_t entity_d = 13;
    std::array<std::uint64_t, 4> game_time_d{0, 0, reinterpret_cast<std::uint64_t>(&entity_d), 0};
    changed(game_time_d.data());
    run_callback();
    CHECK(g_getter_calls.empty());
    set_counters(70, 60);
    update(nullptr, g_engine_d.data());
    CHECK(g_getter_calls == std::vector{call_with(g_engine_d, 13)});
    run_callback();  // seeded with updateCount 60 and nonce 79

#if defined(_MSC_VER)
    // A getter that faults, in the build that guards it (MSVC, the one the game
    // runs): the update goes on, with no counter until a read succeeds again.
    mf3::bridge::publish_update_count();
    update(nullptr, g_engine_d.data());
    CHECK(mf3::bridge::published_update_count() == 60);
    g_getter_faults = true;
    update(nullptr, g_engine_d.data());
    CHECK_FALSE(mf3::bridge::published_update_count().has_value());
    g_getter_faults = false;
    update(nullptr, g_engine_d.data());
    CHECK(mf3::bridge::published_update_count() == 60);
#endif
    flush_command_log();

    const std::lock_guard sink_lock(g_sink_mutex);
    CHECK(generator == before);
    CHECK(g_output.find("reseed nonce=77") != std::string::npos);
    CHECK(g_output.find("gametime entity=5") != std::string::npos);
    CHECK(g_output.find("gametime entity=9") != std::string::npos);
    CHECK(g_output.find("reseed pending tid=" + std::to_string(GetCurrentThreadId()) + " " +
                        seed_text(77, 850)) != std::string::npos);
    CHECK(g_output.find(seed_text(78, 900)) != std::string::npos);
    CHECK(g_output.find(seed_text(78, 50)) != std::string::npos);
    CHECK(g_output.find(seed_text(79, 60)) != std::string::npos);
    // 850, 900, twice 900 again (the callbacks before the first update of the second
    // world: a number of the old world, no read of its memory), 50, 60.
    CHECK(occurrences(g_output, "reseed pending") == 6);
    CHECK(g_output.find("reseed callbacks=12 applied=0 refused=0 explicit=0 unnamed=0 stale=1 "
                        "nocounter=6") != std::string::npos);
    CHECK(g_output.find("gametime engines=4 objects=4") != std::string::npos);
  }
}

TEST_CASE("with every switch off nothing is installed", "[command_log_fail]") {
  PeBuilder pe;
  g_status.clear();

  mf3::bridge::activate_extras(pe.bytes(), status, sink, {});

  CHECK(g_status.empty());
}

TEST_CASE("an unresolved Add is reported and left alone", "[command_log_fail]") {
  PeBuilder pe;
  g_status.clear();

  const auto result = activate_command_log(pe.bytes(), status, sink);

  REQUIRE_FALSE(result);
  REQUIRE(g_status.size() == 1);
  REQUIRE(g_status.front().find("command log DISABLED") != std::string::npos);
}
