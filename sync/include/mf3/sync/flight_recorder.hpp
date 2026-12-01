#pragma once

// Record of executed ticks: the bundle (commands, pause, speed) and the state sums
// taken after the tick. Two uses:
//  * black box: a ring of the last N ticks, dumped to disk when a desync is found;
//  * record / replay on one machine: an unbounded log (capacity 0) written during a
//    session and played back by ReplayPort on the same save, to check determinism
//    without a second computer (docs/SYNC_DESIGN.md §7).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::sync {

struct TickRecord {
  mf3::core::TickBundle bundle;
  std::vector<mf3::core::SumEntry> sums;  // empty on ticks without a sum

  friend bool operator==(const TickRecord&, const TickRecord&) = default;
};

struct DesyncNote {
  mf3::core::Tick tick = 0;
  std::uint16_t sum_id = 0;

  friend bool operator==(const DesyncNote&, const DesyncNote&) = default;
};

class FlightRecorder {
 public:
  // capacity 0: keep everything.
  explicit FlightRecorder(mf3::core::WorldNonce nonce, std::size_t capacity = 0)
      : nonce_(nonce), capacity_(capacity) {}

  void record_tick(const mf3::core::TickBundle& bundle);
  // Attaches sums to the record of `tick`; false when it is no longer in the ring.
  bool record_sums(mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums);
  void note_desync(mf3::core::Tick tick, std::uint16_t sum_id) {
    desync_ = DesyncNote{.tick = tick, .sum_id = sum_id};
  }

  [[nodiscard]] const std::deque<TickRecord>& records() const noexcept { return records_; }
  [[nodiscard]] mf3::core::WorldNonce nonce() const noexcept { return nonce_; }
  [[nodiscard]] const std::optional<DesyncNote>& desync() const noexcept { return desync_; }

  // Binary log ("MF3L", version 1). Errors: TooLarge when a record does not fit.
  [[nodiscard]] mf3::core::Result<mf3::core::Bytes> serialize() const;
  [[nodiscard]] static mf3::core::Result<FlightRecorder> deserialize(
      std::span<const std::uint8_t> bytes);

  // Human readable dump for a bug report: one line per tick and per command
  // (length and FNV-1a of the data, not the data), sums per lane.
  [[nodiscard]] std::string format_text() const;

 private:
  mf3::core::WorldNonce nonce_;
  std::size_t capacity_;
  std::deque<TickRecord> records_;
  std::optional<DesyncNote> desync_;
};

[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::uint8_t> data,
                                    std::uint64_t seed = 14695981039346656037ULL) noexcept;

}  // namespace mf3::sync
