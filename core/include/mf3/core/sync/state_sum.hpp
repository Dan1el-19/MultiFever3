#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

// True on ticks where STATE_SUM is exchanged. interval 0 disables the check.
[[nodiscard]] constexpr bool is_sum_tick(Tick tick, std::uint32_t interval_ticks) noexcept {
  return interval_ticks != 0 && tick % interval_ticks == 0;
}

// A lane value that means "this peer did not sample the lane for this tick" (the game was not
// in a state that can be compared, docs/PROTOCOL.md section 3.3). A lane with this value on
// either side is skipped by the desync detector; a lane that is missing on one side still counts
// as a mismatch. Samplers must never produce it as a real digest (see `sum_value_from_digest`).
inline constexpr std::uint64_t kSumUnsampled = ~std::uint64_t{0};

// Maps a digest onto a real lane value: the reserved wildcard becomes the next value down.
[[nodiscard]] constexpr std::uint64_t sum_value_from_digest(std::uint64_t digest) noexcept {
  return digest == kSumUnsampled ? kSumUnsampled - 1U : digest;
}

// World clock guard (D-157, docs/PROTOCOL.md section 3.3). The game is not stepped per network
// tick, so two peers that pause at the same tick can stand at different simulation update counts;
// the world lanes (balances, road edges, road nodes) then describe two different moments and a
// difference between them proves nothing. A peer that reports its update count in the
// `kSumWorldClock` lane lets the detector see this: when both sides sampled that lane for a tick
// and the counts differ, the guarded lanes below (the clock lane included) are skipped for that
// tick and counted in `clock_skips()`. With equal counts, or with the lane unsampled or absent on
// both sides, every lane is compared as before.
inline constexpr std::uint16_t kSumWorldClock = 10;
inline constexpr std::array<std::uint16_t, 4> kClockGuardedSums = {1, 8, 9, kSumWorldClock};

[[nodiscard]] constexpr bool is_clock_guarded(std::uint16_t sum_id) noexcept {
  for (const std::uint16_t id : kClockGuardedSums) {
    if (id == sum_id) {
      return true;
    }
  }
  return false;
}

struct DesyncFinding {
  ClientId client = 0;
  Tick tick = 0;
  std::uint16_t sum_id = 0;  // first diverging sum

  friend bool operator==(const DesyncFinding&, const DesyncFinding&) = default;
};

// Host-side desync detector. Compares the host's cheap state sums with each
// client's for the same tick. Sums and clients may arrive in any order; a
// comparison happens as soon as both sides for a tick are known. A sum that is
// present on one side only counts as a mismatch; a value of kSumUnsampled on either side skips
// that lane. Entries older than `window`
// ticks (behind the newest tick seen) are dropped.
class DesyncDetector {
 public:
  explicit DesyncDetector(WorldNonce nonce, std::uint32_t window_ticks = 64)
      : nonce_(nonce), window_(window_ticks) {}

  // Errors: WrongNonce, DuplicateSum. The vector holds one finding per client
  // whose sums for that tick already arrived and differ.
  [[nodiscard]] Result<std::vector<DesyncFinding>> record_host(const StateSum& sums);

  // Errors: WrongNonce, DuplicateSum. The vector is empty or has one finding.
  [[nodiscard]] Result<std::vector<DesyncFinding>> record_client(ClientId client,
                                                                 const StateSum& sums);

  // A new world session (after resync): forget everything.
  void reset(WorldNonce nonce);

  // Comparisons (host and client sums for one tick) whose guarded lanes were skipped because the
  // two peers reported different world clocks. Not reset by `reset`.
  [[nodiscard]] std::uint64_t clock_skips() const noexcept { return clock_skips_; }

 private:
  using Sums = std::vector<SumEntry>;  // sorted by sum_id, unique

  void prune();
  [[nodiscard]] std::optional<std::uint16_t> compare(const Sums& host, const Sums& client);

  WorldNonce nonce_;
  std::uint32_t window_;
  Tick newest_ = 0;
  std::uint64_t clock_skips_ = 0;
  std::map<Tick, Sums> host_;
  std::map<std::pair<Tick, ClientId>, Sums> waiting_clients_;  // host sums not seen yet
};

}  // namespace mf3::core
