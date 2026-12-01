#pragma once

// How a lockstep tick relates to the game clock, and how fast the host emits ticks.
//
// A lockstep `Tick` is a round counter of the session (docs/NET_DESIGN.md §0). The
// game is frozen by mf3 and let run for an exact number of simulation updates per
// tick: `steps_for_tick`. In a paused tick there are no updates, but the tick still
// happens (commands are executed in it, at the pause rate of 5 Hz).

#include <cstdint>

#include "mf3/core/types.hpp"

namespace mf3::sync {

using TimeMs = std::uint64_t;

struct TickMapConfig {
  // Game updates per lockstep tick at speed 1. Calibrated by measurement in the
  // game **[DO WERYFIKACJI]**: the game's update rate and the tick rate are not
  // known yet.
  std::uint32_t steps_per_tick_1x = 1;
};

[[nodiscard]] constexpr std::uint64_t steps_for_tick(const TickMapConfig& cfg, bool paused,
                                                     std::uint8_t speed) noexcept {
  if (paused || speed == 0) {
    return 0;
  }
  return static_cast<std::uint64_t>(cfg.steps_per_tick_1x) * speed;
}

// Wall-clock cadence of the host's ticks: `rate_hz` ticks per second, a bounded
// burst to catch up after a stall, otherwise the lost time is forgotten.
class TickTimer {
 public:
  explicit TickTimer(std::uint32_t rate_hz, std::uint32_t max_catchup_ticks = 4) noexcept;

  [[nodiscard]] bool due(TimeMs now) noexcept;
  // Call after a tick was started because due() returned true.
  void on_tick(TimeMs now) noexcept;
  [[nodiscard]] TimeMs interval_ms() const noexcept { return interval_ms_; }

 private:
  TimeMs interval_ms_;
  std::uint32_t max_catchup_;
  bool started_ = false;
  TimeMs next_due_ = 0;
};

}  // namespace mf3::sync
