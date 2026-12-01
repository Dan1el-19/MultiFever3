// End to end on a synthetic module: resolve Add, hook it, call it, read the log.
#include <windows.h>

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "command_list_image.hpp"
#include "mf3/bridge/command_capture.hpp"
#include "mf3/bridge/command_log.hpp"

namespace {

using namespace mf3::test;
using mf3::bridge::activate_command_log;
using mf3::bridge::flush_command_log;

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
  std::uint32_t at = kAdd;
  for (int i = 0; i < 16; ++i) pe.put8(at++, 0x90);
  for (const std::uint32_t byte : {0x48U, 0x89U, 0xD0U, 0xC3U}) pe.put8(at++, byte);
  std::ranges::copy(pe.bytes(), memory);
  return {memory, kImageSize};
}

using AddFn = void* (*)(void*, void*, void*, void*, void*);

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

  const std::lock_guard lock(g_sink_mutex);
  CHECK(command == command_before);
  CHECK(occurrences(g_output, "add seq=") == 3);
  CHECK(occurrences(g_output, " type=12 sample=3/3") == 1);
  CHECK(occurrences(g_output, "progress 0xabcd 0x0") == 3);
  CHECK(g_output.find("count caller=0xffffffff type=12 n=5") != std::string::npos);
  CHECK(g_output.find("counts total=5 keys=1 dropped=0") != std::string::npos);
  // A second activation would hook the hook: refused.
  REQUIRE_FALSE(activate_command_log(module, status, sink));
}

TEST_CASE("an unresolved Add is reported and left alone", "[command_log_fail]") {
  PeBuilder pe;
  g_status.clear();

  const auto result = activate_command_log(pe.bytes(), status, sink);

  REQUIRE_FALSE(result);
  REQUIRE(g_status.size() == 1);
  REQUIRE(g_status.front().find("command log DISABLED") != std::string::npos);
}
