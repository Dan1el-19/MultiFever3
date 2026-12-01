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

// An executable copy whose Add is real code: `mov rax, rdx; ret` after some nops,
// like the real function returning its result buffer.
std::span<std::byte> executable_module() {
  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  PeBuilder pe;
  add_command_list(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
  add_scripts(pe);
  add_reseed(pe, {.base = reinterpret_cast<std::uint64_t>(memory)});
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
  std::uint32_t at = kAdd;
  for (int i = 0; i < 16; ++i) pe.put8(at++, 0x90);
  for (const std::uint32_t byte : {0x48U, 0x89U, 0xD0U, 0xC3U}) pe.put8(at++, byte);
  std::ranges::copy(pe.bytes(), memory);
  return {memory, kImageSize};
}

using AddFn = void* (*)(void*, void*, void*, void*, void*);
// The script runner takes eight arguments, the last four on the stack.
using RunnerFn = void (*)(void*, void*, void*, void*, std::uint64_t, const void*, void*, void*);
using VoidFn = void (*)(void*);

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
    const volatile VoidFn update = reinterpret_cast<VoidFn>(module.data() + kUpdate);
    const volatile VoidFn install = reinterpret_cast<VoidFn>(module.data() + kInstaller);
    std::array<std::byte, 8> wrapper{};  // its first qword is the Lua state
    for (int i = 0; i < 3; ++i)
      runner(nullptr, nullptr, nullptr, nullptr, 7, name.data(), nullptr, nullptr);
    update(nullptr);
    install(wrapper.data());
    flush_command_log();

    const std::lock_guard lock(g_sink_mutex);
    const std::string thread = "tid=" + std::to_string(GetCurrentThreadId());
    CHECK(g_output.find("script first " + thread + " id=7 name=ui/script | ") != std::string::npos);
    CHECK(g_output.find("scriptcount " + thread + " id=7 n=3") != std::string::npos);
    CHECK(g_output.find("update first " + thread) != std::string::npos);
    CHECK(g_output.find("updates total=1 switches=1") != std::string::npos);
    CHECK(g_output.find("luastate " + thread) != std::string::npos);
    REQUIRE_FALSE(mf3::bridge::activate_script_log(module, status));

    // The reseeding. Another game build: refused, nothing hooked.
    g_status.clear();
    REQUIRE_FALSE(mf3::bridge::activate_reseed(module, status, *scripts, 0));
    REQUIRE(g_status.size() == 1);
    CHECK(g_status.front().find("reseed DISABLED") != std::string::npos);

    const auto build = mf3::bridge::read_build_fingerprint(module);
    REQUIRE(build);
    g_status.clear();
    const auto reseed = mf3::bridge::activate_reseed(module, status, *scripts, 0, *build);
    INFO(g_status.back());
    REQUIRE(reseed);
    CHECK(reseed->callback_count == ReseedTargets::kExpectedCallbacks);
    CHECK(g_status.back().find("reseed ACTIVE") != std::string::npos);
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
    std::fputs("STEP before callback\n", stderr);
    script_callback(const_cast<std::uint64_t*>(arguments.data()));
    std::fputs("STEP after callback\n", stderr);
    random(const_cast<std::uint64_t*>(closure.data()));
    std::fputs("STEP after random 1\n", stderr);
    random(const_cast<std::uint64_t*>(closure.data()));  // nothing pending any more
    std::fputs("STEP after random 2\n", stderr);
    flush_command_log();
    std::fputs("STEP after flush\n", stderr);

    const std::lock_guard sink_lock(g_sink_mutex);
    CHECK(generator == before);
    CHECK(g_output.find("reseed pending tid=" + std::to_string(GetCurrentThreadId())) !=
          std::string::npos);
    CHECK(g_output.find("reseed callbacks=1 applied=0 refused=0 explicit=0 unnamed=0 stale=1") !=
          std::string::npos);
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
