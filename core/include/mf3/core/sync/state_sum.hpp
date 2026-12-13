#pragma once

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

// Lane id of the game's update counter (D-154), reported next to the world lanes. The games are
// not stepped per tick, so two peers that pause at the same network tick stand on different
// updates and their worlds legitimately differ. A lane that depends on the world state
// (`is_clock_gated_lane`) is compared only when the clock lane is present on both sides with the
// same value; the clock lane itself never counts as a mismatch, and a peer that does not report
// it (no counter, or world sums off) leaves the comparison as it was.
inline constexpr std::uint16_t kSumClockLane = 10;

// Lanes 1 (balances), 8 (road edges) and 9 (road nodes) read the world and depend on the clock.
[[nodiscard]] constexpr bool is_clock_gated_lane(std::uint16_t sum_id) noexcept {
  return sum_id == 1 || sum_id == 8 || sum_id == 9;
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

 private:
  using Sums = std::vector<SumEntry>;  // sorted by sum_id, unique

  void prune();

  WorldNonce nonce_;
  std::uint32_t window_;
  Tick newest_ = 0;
  std::map<Tick, Sums> host_;
  std::map<std::pair<Tick, ClientId>, Sums> waiting_clients_;  // host sums not seen yet
};

}  // namespace mf3::core
