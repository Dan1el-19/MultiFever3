#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <cstring>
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

TEST_CASE("a generator is accepted only with a plausible position and first word", "[reseed]") {
  CHECK(generator_looks_valid(kMtWords, 1));
  CHECK(generator_looks_valid(1, 0xFFFFFFFFU));
  CHECK_FALSE(generator_looks_valid(0, 1));
  CHECK_FALSE(generator_looks_valid(kMtWords + 1, 1));
  CHECK_FALSE(generator_looks_valid(0xFFFFFFFFFFFFFFFFULL, 1));
  CHECK_FALSE(generator_looks_valid(kMtWords, 0));
}

TEST_CASE("a seeded state looks valid to the check", "[reseed]") {
  for (const std::uint32_t seed : {0U, 1U, 5489U, 0xDEADBEEFU}) {
    std::array<std::uint32_t, kMtWords> words{};
    mt19937_state(seed, words);
    CHECK(generator_looks_valid(kMtWords, words[0]));
  }
}

namespace {

constexpr std::uint64_t kFrame = 0x7FF600000000ULL;
constexpr std::uint64_t kReturn = 0x140001234;
std::uint64_t g_slot = kReturn;

bool fake_stack(std::uint64_t address, void* out, std::size_t size) noexcept {
  if (address != kFrame || size != sizeof g_slot) return false;
  std::memcpy(out, &g_slot, size);
  return true;
}

PendingSeed announced() {
  g_slot = kReturn;
  return {.pending = true, .seed = 5, .frame = kFrame, .return_address = kReturn};
}

}  // namespace

TEST_CASE("a seed is live while the callback is on the stack", "[reseed][pending]") {
  const PendingSeed pending = announced();

  CHECK(pending_is_live(pending, kFrame - 0x400, fake_stack));
  CHECK(pending_is_live(pending, kFrame - 8, fake_stack));
}

TEST_CASE("a seed is dead once the callback has returned", "[reseed][pending]") {
  PendingSeed pending = announced();

  SECTION("no seed at all") {
    pending.pending = false;
    CHECK_FALSE(pending_is_live(pending, kFrame - 0x400, fake_stack));
  }
  SECTION("the draw is not below the callback's frame") {
    CHECK_FALSE(pending_is_live(pending, kFrame, fake_stack));
    CHECK_FALSE(pending_is_live(pending, kFrame + 0x100, fake_stack));
  }
  SECTION("the draw is implausibly far below") {
    CHECK_FALSE(pending_is_live(pending, kFrame - kMaxCallbackStack - 8, fake_stack));
    CHECK(pending_is_live(pending, kFrame - kMaxCallbackStack, fake_stack));
  }
  SECTION("the slot of the return address was reused by another call") {
    g_slot = 0x140009999;
    CHECK_FALSE(pending_is_live(pending, kFrame - 0x400, fake_stack));
  }
  SECTION("the slot cannot be read") {
    pending.frame = kFrame + 8;
    CHECK_FALSE(pending_is_live(pending, kFrame - 0x400, fake_stack));
  }
  SECTION("a default (cleared) seed") {
    CHECK_FALSE(pending_is_live(PendingSeed{}, kFrame - 0x400, fake_stack));
  }
}

TEST_CASE("the layout constants describe the MSVC generator object", "[reseed]") {
  CHECK(kMtIndexOffset == 0x9C0);
  CHECK(kMtObjectSize == kMtIndexOffset + sizeof(std::uint64_t));
}

namespace {

std::array<std::byte, kGameTimeSize> component(std::int32_t ticks, std::int32_t updates) {
  std::array<std::byte, kGameTimeSize> bytes{};
  std::memcpy(bytes.data() + kGameTimeTicksOffset, &ticks, sizeof ticks);
  std::memcpy(bytes.data() + kGameTimeUpdatesOffset, &updates, sizeof updates);
  return bytes;
}

}  // namespace

TEST_CASE("the counters are read from their fields of the GameTime component",
          "[reseed][gametime]") {
  const auto counters = decode_game_time(component(724, 681));

  REQUIRE(counters);
  CHECK(counters->ticks == 724);
  CHECK(counters->updates == 681);
  CHECK(decode_game_time(component(0, 0)));
  CHECK(decode_game_time(component(5, 5)));
}

TEST_CASE("counters that cannot be right are refused", "[reseed][gametime]") {
  CHECK_FALSE(decode_game_time(component(10, 11)));      // more updates than ticks
  CHECK_FALSE(decode_game_time(component(10, -1)));      // negative
  CHECK_FALSE(decode_game_time(component(-5, -9)));      // negative
  CHECK_FALSE(decode_game_time(component(1 << 30, 5)));  // not plausible for a game
  CHECK_FALSE(decode_game_time(component(0x7FFFFFFF, 0x7FFFFFFF)));
  // All zeros (a component that was never filled) is a valid beginning of a game.
  CHECK(decode_game_time(std::array<std::byte, kGameTimeSize>{}));
}

TEST_CASE("the seed follows the counter of the game and the nonce of the world",
          "[reseed][gametime]") {
  // Two instances that load the same world see the same counter and nonce: same seed.
  const auto a = reseed_value(77, "mod", "gs.lua", decode_game_time(component(900, 850))->updates);
  const auto b = reseed_value(77, "mod", "gs.lua", decode_game_time(component(901, 850))->updates);
  CHECK(a == b);  // tickCount is not part of it (it also grows while paused)
  CHECK(a != reseed_value(78, "mod", "gs.lua", 850));  // a reloaded world has a new nonce
  CHECK(a != reseed_value(77, "mod", "gs.lua", 851));
}
