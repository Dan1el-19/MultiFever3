#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <random>

#include "mf3/bridge/reseed.hpp"

namespace {

using namespace mf3::bridge;

// The game's generator: regenerates all words when the position is at the end,
// then draws the next one (transcribed from its refill and its random function).
std::uint32_t draw(std::array<std::uint32_t, kMtWords>& w, std::size_t& position) {
  constexpr std::uint32_t kMatrix = 0x9908B0DFU;
  if (position == kMtWords) {
    const auto twist = [&](std::size_t i, std::uint32_t next, std::uint32_t source) {
      return ((((next ^ w[i]) & 0x7FFFFFFEU) ^ w[i]) >> 1U) ^ ((next & 1U) * kMatrix) ^ source;
    };
    for (std::size_t i = 0; i < kMtWords - 1; ++i) {
      w[i] = twist(i, w[i + 1], i < 227 ? w[i + 397] : w[i - 227]);
    }
    w[kMtWords - 1] = twist(kMtWords - 1, w[0], w[396]);
    position = 0;
  }
  std::uint32_t y = w[position++];
  y ^= y >> 11U;
  y ^= (y & 0xFF3A58ADU) << 7U;
  y ^= (y & 0xFFFFDF8CU) << 15U;
  return (y >> 18U) ^ y;
}

}  // namespace

TEST_CASE("a seeded state gives the draws of std::mt19937 in the game's generator", "[reseed]") {
  for (const std::uint32_t seed : {0U, 1U, 5489U, 683U, 163006U, 0xDEADBEEFU}) {
    std::array<std::uint32_t, kMtWords> words{};
    mt19937_state(seed, words);
    std::size_t position = kMtWords;
    std::mt19937 reference(seed);
    for (int i = 0; i < 1500; ++i) REQUIRE(draw(words, position) == reference());
  }
}

TEST_CASE("the reseed value depends on every input and nothing else", "[reseed]") {
  const auto base = reseed_value(1, "mod", "script.gs", 100);

  CHECK(base == reseed_value(1, "mod", "script.gs", 100));
  CHECK(base != reseed_value(2, "mod", "script.gs", 100));
  CHECK(base != reseed_value(1, "mod2", "script.gs", 100));
  CHECK(base != reseed_value(1, "mod", "other.gs", 100));
  CHECK(base != reseed_value(1, "mod", "script.gs", 101));
  CHECK(reseed_value(1, "ab", "c", 0) != reseed_value(1, "a", "bc", 0));
}

TEST_CASE("the layout constants describe the MSVC generator object", "[reseed]") {
  CHECK(kMtIndexOffset == 0x9C0);
  CHECK(kMtObjectSize == kMtIndexOffset + sizeof(std::uint64_t));
}
