#pragma once

// World state sums for the desync detector (D-112): the balances of the accounts, the edges and
// the nodes of the road and rail network. The game is not stepped per tick yet, so the values can
// only be compared while it stands still: the Lua side (mod/mf3_bridge/content/mf3_world_sums.lua)
// reads them while the session is paused and the replay queue is idle and has been quiet for a
// settle window; at every other sum tick a peer reports the lanes as `kSumUnsampled`, which the
// detector skips (docs/PROTOCOL.md section 3.3). Portable: the bridge feeds it, tests fake it.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"
#include "mf3/sync/ports.hpp"
#include "mf3/sync/tick_pacing.hpp"

namespace mf3::sync {

// What the Lua side read from the game at one instant. A lane value of 0 means the lane could
// not be read (missing API, a failure while reading): it is reported as unsampled.
struct WorldReport {
  std::uint64_t epoch = 0;  // WorldReportBook::epoch() at the moment Lua was told to read
  std::uint64_t money = 0;
  std::uint64_t edges = 0;
  std::uint64_t nodes = 0;
  std::uint32_t accounts = 0;
  std::uint32_t edge_count = 0;
  std::uint32_t node_count = 0;

  friend bool operator==(const WorldReport&, const WorldReport&) = default;
};

// The part of the game's state that decides whether it can be read for a comparison.
struct WorldSettle {
  bool paused = false;      // the session shows the game as paused
  bool queue_idle = false;  // no replay job is pending or in flight
  TimeMs now = 0;
};
using SettleProbe = std::function<WorldSettle()>;

class IWorldReportSource {
 public:
  virtual ~IWorldReportSource() = default;
  // The latest report if it still describes the game as it is now: paused, queue idle, and no
  // command executed, replay acknowledged or pause change since it was read.
  [[nodiscard]] virtual std::optional<WorldReport> settled_report() = 0;
};

// Thread-safe: activity is noted from the sync thread and the IPC handler, reports arrive on the
// GUI thread, the sampler runs on the sync thread.
class WorldReportBook final : public IWorldReportSource {
 public:
  // Lua is asked again for the same state after this long without a report (a lost reply).
  static constexpr TimeMs kRetryMs = 5000;

  // A world is "settled" when `settle_ms` have passed since the last activity.
  WorldReportBook(SettleProbe probe, TimeMs settle_ms)
      : probe_(std::move(probe)), settle_ms_(settle_ms) {}

  // A command was executed (local or remote), a replay job was queued or acknowledged, or the
  // pause state changed: anything that can change the world or means it is about to change.
  void note_activity(TimeMs now) noexcept {
    last_ms_.store(now, std::memory_order_release);
    epoch_.fetch_add(1, std::memory_order_acq_rel);
  }
  [[nodiscard]] std::uint64_t epoch() const noexcept {
    return epoch_.load(std::memory_order_acquire);
  }

  // Lua asks whether it should read the world now. Returns the epoch to stamp the report with.
  [[nodiscard]] std::optional<std::uint64_t> want();

  // Errors: BadValue (stale epoch or the world is not settled any more).
  [[nodiscard]] mf3::core::Result<void> accept(const WorldReport& report);

  [[nodiscard]] std::optional<WorldReport> settled_report() override;

  // A new session or world: forget the report and count from scratch.
  void reset();

 private:
  [[nodiscard]] bool settled_now(const WorldSettle& s) const noexcept;

  SettleProbe probe_;
  TimeMs settle_ms_;
  std::atomic<std::uint64_t> epoch_{1};
  std::atomic<TimeMs> last_ms_{0};
  std::mutex mutex_;
  std::optional<WorldReport> report_;
  std::uint64_t last_wanted_epoch_ = 0;
  TimeMs last_wanted_ms_ = 0;
};

// Decorates a command executor: every command that runs, whatever the result, is activity.
class ActivityExecutor final : public ICommandExecutor {
 public:
  using Clock = std::function<TimeMs()>;
  ActivityExecutor(ICommandExecutor& inner, WorldReportBook& book, Clock clock)
      : inner_(inner), book_(book), clock_(std::move(clock)) {}

  [[nodiscard]] mf3::core::Result<void> execute(const mf3::core::BundleCmd& cmd,
                                                const ExecContext& ctx) override {
    book_.note_activity(clock_());
    auto res = inner_.execute(cmd, ctx);
    // A second note after the call: a local command is released to the game by the call.
    book_.note_activity(clock_());
    return res;
  }

 private:
  ICommandExecutor& inner_;
  WorldReportBook& book_;
  Clock clock_;
};

// Adds the world lanes to the lanes of an inner sampler. With no source it is transparent.
// With a world clock (D-157) it also adds lane kLaneWorldClock: the game's simulation update count
// at the sampled state (unsampled when there is no report or no count), so that the detector skips
// the world lanes of two peers that paused at different update counts.
class WorldSumSampler final : public IStateSampler {
 public:
  using LogFn = std::function<void(std::string_view)>;
  using WorldClockFn = std::function<std::optional<std::int64_t>()>;
  WorldSumSampler(IStateSampler& inner, IWorldReportSource* source, LogFn log = {})
      : inner_(inner), source_(source), log_(std::move(log)) {}

  // Call before the first sample. An empty function turns the clock lane off.
  void set_world_clock(WorldClockFn clock) { clock_ = std::move(clock); }

  [[nodiscard]] std::vector<mf3::core::SumEntry> sample(mf3::core::Tick tick) override;

  [[nodiscard]] std::uint64_t sampled_ticks() const noexcept { return sampled_; }
  [[nodiscard]] std::uint64_t unsampled_ticks() const noexcept { return unsampled_; }

 private:
  IStateSampler& inner_;
  IWorldReportSource* source_ = nullptr;
  LogFn log_;
  WorldClockFn clock_;
  std::uint64_t sampled_ = 0;
  std::uint64_t unsampled_ = 0;
  std::optional<bool> last_was_sampled_;
};

}  // namespace mf3::sync
