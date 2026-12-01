#include "mf3/bridge/reseed.hpp"

#include <cstring>

namespace mf3::bridge {
namespace {

constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ULL;

void mix(std::uint64_t& hash, std::uint8_t byte) noexcept { hash = (hash ^ byte) * kFnvPrime; }

void mix(std::uint64_t& hash, std::uint64_t value) noexcept {
  for (unsigned i = 0; i < 8; ++i) mix(hash, static_cast<std::uint8_t>(value >> (8 * i)));
}

void mix(std::uint64_t& hash, std::string_view text) noexcept {
  for (const char c : text) mix(hash, static_cast<std::uint8_t>(c));
  mix(hash, std::uint8_t{0});  // so that ("ab", "c") differs from ("a", "bc")
}

}  // namespace

std::optional<GameTimeCounters> decode_game_time(
    std::span<const std::byte, kGameTimeSize> component) noexcept {
  constexpr std::int32_t kMaxTicks = 1 << 30;
  GameTimeCounters counters;
  std::memcpy(&counters.ticks, component.data() + kGameTimeTicksOffset, sizeof counters.ticks);
  std::memcpy(&counters.updates, component.data() + kGameTimeUpdatesOffset,
              sizeof counters.updates);
  if (counters.updates < 0 || counters.ticks < counters.updates || counters.ticks >= kMaxTicks) {
    return std::nullopt;
  }
  return counters;
}

std::uint32_t reseed_value(std::uint64_t world_nonce, std::string_view first,
                           std::string_view second, std::uint64_t counter) noexcept {
  std::uint64_t hash = kFnvOffset;
  mix(hash, world_nonce);
  mix(hash, first);
  mix(hash, second);
  mix(hash, counter);
  return static_cast<std::uint32_t>(hash ^ (hash >> 32U));
}

void mt19937_state(std::uint32_t seed, std::span<std::uint32_t, kMtWords> words) noexcept {
  constexpr std::uint32_t kMultiplier = 1812433253U;
  constexpr std::uint32_t kMatrix = 0x9908B0DFU;
  constexpr std::size_t kShift = 397;
  words[0] = seed;
  for (std::size_t i = 1; i < kMtWords; ++i) {
    words[i] = kMultiplier * (words[i - 1] ^ (words[i - 1] >> 30U)) + static_cast<std::uint32_t>(i);
  }
  // The first word is stored already mixed with the last twist, which is how the
  // game's generator regenerates the rest lazily.
  std::uint32_t twist = words[kMtWords - 1] ^ words[kShift - 1];
  twist = static_cast<std::int32_t>(twist) < 0 ? ((twist ^ (kMatrix & 0x7FFFFFFFU)) << 1U) | 1U
                                               : twist << 1U;
  words[0] = ((words[0] ^ twist) & 0x7FFFFFFFU) ^ words[0];
  bool zero = true;
  for (const std::uint32_t word : words) zero = zero && word == 0;
  if (zero) words[0] = 0x80000000U;
}

bool generator_looks_valid(std::uint64_t position, std::uint32_t first_word) noexcept {
  return position >= 1 && position <= kMtWords && first_word != 0;
}

bool pending_is_live(const PendingSeed& pending, std::uint64_t rsp_now, ReadFn read) noexcept {
  if (!pending.pending || pending.frame == 0 || rsp_now >= pending.frame ||
      pending.frame - rsp_now > kMaxCallbackStack) {
    return false;
  }
  std::uint64_t slot = 0;
  return read(pending.frame, &slot, sizeof slot) && slot == pending.return_address;
}

}  // namespace mf3::bridge
