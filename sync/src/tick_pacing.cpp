#include "mf3/sync/tick_pacing.hpp"

#include <algorithm>

namespace mf3::sync {

TickTimer::TickTimer(std::uint32_t rate_hz, std::uint32_t max_catchup_ticks) noexcept
    : interval_ms_(std::max<TimeMs>(1, 1000 / std::max<std::uint32_t>(1, rate_hz))),
      max_catchup_(max_catchup_ticks) {}

bool TickTimer::due(TimeMs now) noexcept {
  if (!started_) {
    started_ = true;
    next_due_ = now;
  }
  return now >= next_due_;
}

void TickTimer::on_tick(TimeMs now) noexcept {
  next_due_ += interval_ms_;
  // Further behind than the allowed burst: forget the lost time.
  if (now > next_due_ && now - next_due_ > static_cast<TimeMs>(max_catchup_) * interval_ms_) {
    next_due_ = now;
  }
}

}  // namespace mf3::sync
