// End to end on a synthetic module: resolve, hook, and call the hooked code.
#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "mf3/bridge/activate.hpp"
#include "pe_builder.hpp"

namespace {

using mf3::bridge::activate;
using mf3::core::Errc;
using mf3::test::kImageSize;
using mf3::test::kText;
using mf3::test::PeBuilder;

constexpr std::uint32_t kNewState = kText + 0x000;
constexpr std::uint32_t kMakeSeed = kText + 0x100;
constexpr std::uint32_t kOriginalSeed = 0x11223344;

std::vector<std::string> g_log;
void record(const char* line) noexcept { g_log.emplace_back(line); }

// An executable copy of a synthetic image whose makeseed is real code:
// `mov eax, kOriginalSeed; ret`, followed by the (never executed) instructions
// the resolver identifies it by.
std::span<std::byte> executable_module() {
  PeBuilder pe;
  pe.function(kNewState, kNewState + 0x80);
  pe.call(kNewState + 0x10, kMakeSeed);
  pe.function(kMakeSeed, kMakeSeed + 0x70);
  pe.put8(kMakeSeed, 0xB8);
  pe.put32(kMakeSeed + 1, kOriginalSeed);
  pe.put8(kMakeSeed + 5, 0xC3);
  for (std::uint32_t at = kMakeSeed + 6; at < kMakeSeed + 0x70; ++at) pe.put8(at, 0xCC);
  pe.call_import(kMakeSeed + 0x20);
  pe.lea(kMakeSeed + 0x30, kNewState);

  auto* memory = static_cast<std::byte*>(
      VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
  std::ranges::copy(pe.bytes(), memory);
  return {memory, kImageSize};
}

unsigned int call_seed(std::span<std::byte> module) {
  using Fn = unsigned int (*)(void*);
  const volatile Fn fn = reinterpret_cast<Fn>(module.data() + kMakeSeed);
  return fn(nullptr);
}

}  // namespace

TEST_CASE("nothing is hooked when a target does not resolve", "[activate]") {
  PeBuilder pe("_time32");
  g_log.clear();

  const auto result = activate(pe.bytes(), 7, record);

  REQUIRE_FALSE(result);
  REQUIRE(result.error() == Errc::NotFound);
  REQUIRE(g_log.size() == 1);
  REQUIRE(g_log.front().find("FAIL-CLOSED") != std::string::npos);
}

TEST_CASE("after activation makeseed returns the fixed seed", "[activate]") {
  const auto module = executable_module();
  REQUIRE(call_seed(module) == kOriginalSeed);
  g_log.clear();

  const auto result = activate(module, 0xCAFEF00D, record);

  REQUIRE(result);
  REQUIRE(result->makeseed_rva == kMakeSeed);
  REQUIRE(call_seed(module) == 0xCAFEF00D);
  REQUIRE(std::ranges::any_of(g_log, [](const std::string& line) {
    return line.find("original=0x11223344") != std::string::npos;
  }));
  // A second activation would hook the hook: refused.
  REQUIRE_FALSE(activate(module, 1, record));
  REQUIRE(call_seed(module) == 0xCAFEF00D);
}
