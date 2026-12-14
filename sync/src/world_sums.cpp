#include "mf3/sync/world_sums.hpp"

#include <format>
#include <utility>

#include "mf3/core/sync/state_sum.hpp"

namespace mf3::sync {

namespace {

// The detector's clock guard (core) names the lanes by number; keep both sides in step.
static_assert(kLaneWorldClock == mf3::core::kSumWorldClock);
static_assert(mf3::core::is_clock_guarded(kLaneFinance) &&
              mf3::core::is_clock_guarded(kLaneRoadEdges) &&
              mf3::core::is_clock_guarded(kLaneRoadNodes) &&
              !mf3::core::is_clock_guarded(kLaneSimTick));

std::uint64_t lane_value(std::uint64_t digest) noexcept {
  return digest == 0 ? mf3::core::kSumUnsampled : mf3::core::sum_value_from_digest(digest);
}

}  // namespace

bool WorldReportBook::settled_now(const WorldSettle& s) const noexcept {
  if (!s.paused || !s.queue_idle) {
    return false;
  }
  const TimeMs last = last_ms_.load(std::memory_order_acquire);
  return s.now >= last && s.now - last >= settle_ms_;
}

std::optional<std::uint64_t> WorldReportBook::want() {
  const WorldSettle s = probe_();
  const std::uint64_t epoch = epoch_.load(std::memory_order_acquire);
  if (!settled_now(s)) {
    return std::nullopt;
  }
  const std::lock_guard lock(mutex_);
  if (report_ && report_->epoch == epoch) {
    return std::nullopt;  // already read for this state
  }
  // Asked for this state and nothing came back: ask again only after a pause (a lost reply),
  // not every frame, so a broken reader is not driven continuously.
  if (last_wanted_epoch_ == epoch && s.now >= last_wanted_ms_ &&
      s.now - last_wanted_ms_ < kRetryMs) {
    return std::nullopt;
  }
  last_wanted_epoch_ = epoch;
  last_wanted_ms_ = s.now;
  return epoch;
}

mf3::core::Result<void> WorldReportBook::accept(const WorldReport& report) {
  const WorldSettle s = probe_();
  if (report.epoch != epoch_.load(std::memory_order_acquire) || !settled_now(s)) {
    return mf3::core::fail(mf3::core::Errc::BadValue);
  }
  const std::lock_guard lock(mutex_);
  report_ = report;
  return {};
}

std::optional<WorldReport> WorldReportBook::settled_report() {
  const WorldSettle s = probe_();
  const std::uint64_t epoch = epoch_.load(std::memory_order_acquire);
  if (!s.paused || !s.queue_idle) {
    return std::nullopt;
  }
  const std::lock_guard lock(mutex_);
  if (!report_ || report_->epoch != epoch) {
    return std::nullopt;
  }
  return report_;
}

void WorldReportBook::reset() {
  const std::lock_guard lock(mutex_);
  report_.reset();
  last_wanted_epoch_ = 0;
  last_wanted_ms_ = 0;
  epoch_.fetch_add(1, std::memory_order_acq_rel);
}

std::vector<mf3::core::SumEntry> WorldSumSampler::sample(mf3::core::Tick tick) {
  auto sums = inner_.sample(tick);
  if (source_ == nullptr) {
    return sums;
  }
  const auto report = source_->settled_report();
  const bool have = report.has_value();
  // The game stands still while a report is settled (paused, queue idle), so the update count read
  // now is the one at which the report was read.
  std::optional<std::int64_t> updates;
  if (have && clock_) {
    updates = clock_();
    if (updates && *updates < 0) {
      updates.reset();
    }
  }
  if (clock_) {
    sums.push_back(
        {.sum_id = kLaneWorldClock,
         .value = updates ? mf3::core::sum_value_from_digest(static_cast<std::uint64_t>(*updates))
                          : mf3::core::kSumUnsampled});
  }
  if (have) {
    ++sampled_;
    sums.push_back({.sum_id = kLaneFinance, .value = lane_value(report->money)});
    sums.push_back({.sum_id = kLaneRoadEdges, .value = lane_value(report->edges)});
    sums.push_back({.sum_id = kLaneRoadNodes, .value = lane_value(report->nodes)});
  } else {
    ++unsampled_;
    for (const std::uint16_t lane : {kLaneFinance, kLaneRoadEdges, kLaneRoadNodes}) {
      sums.push_back({.sum_id = lane, .value = mf3::core::kSumUnsampled});
    }
  }
  if (log_ && (have || !last_was_sampled_ || *last_was_sampled_ != have)) {
    // Logged on every change, and for every sampled tick: the counts are what shows, on a
    // desync, which side has more edges or nodes (the sums themselves are in the flight record).
    if (have) {
      std::string line = std::format("sync: world sums tick={} accounts={} edges={} nodes={}", tick,
                                     report->accounts, report->edge_count, report->node_count);
      if (clock_) {
        line += updates ? std::format(" updates={}", *updates) : std::string(" updates=-");
      }
      log_(line);
    } else {
      log_(std::format("sync: world sums tick={} unsampled (game not paused and settled)", tick));
    }
  }
  last_was_sampled_ = have;
  return sums;
}

}  // namespace mf3::sync
