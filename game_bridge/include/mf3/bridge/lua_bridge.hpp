#pragma once

// Portable C++ <-> Lua command bridge (docs/SYNC_DESIGN.md §11).
//
// Connects mod/mf3_bridge (Lua 5.2, using mod/mf3_codec) to the native lockstep stitch:
//  1. Outbound staging (sender GUI Lua -> NativeCommandEncoder):
//     Before calling the original `api.cmd.sendCommand(cmd)`, the Lua wrapper encodes `cmd`
//     with `mf3_codec.encode` and stages `(type_id, bytes)` for the calling thread.
//     Synchronous `CommandList::Add` immediately consumes the staged payload, defers the
//     native Command + callback in DeferredStore, and transmits `CmdKind::ApiCmd` over TCP.
//  2. Inbound replay queue (HybridCommandExecutor -> receiver Lua):
//     Validated remote `ApiCmd` commands are pushed into a bounded FIFO queue. The receiver's
//     `updateScript` ("sim") polls and replays them via `mf3_codec.replay` (which runs
//     synchronously bypassing Add). While the session is paused, engine `updateScript` stops,
//     so `guiUpdateScript` ("gui") is permitted to drain the queue inside a per-thread
//     `mf3::sync::ReplayScope` so replayed commands pass through `CommandList::Add`.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/auto_mailbox.hpp"
#include "mf3/bridge/config.hpp"
#include "mf3/core/types.hpp"
#include "mf3/sync/lua_replay.hpp"
#include "mf3/sync/tick_stepper.hpp"
#include "mf3/sync/world_sums.hpp"

namespace mf3::bridge {

struct LuaBridgeConfig {
  std::size_t max_replay_queue = 256;
  std::size_t max_in_flight = 64;
  std::size_t max_outcomes = 256;
  std::size_t max_staged_threads = 32;
  // How take_staged_cmd matches a stage with the Add call (config.hpp, `stage_match`).
  StageMatch stage_match = StageMatch::Thread;
  // Latest mode: stages of OTHER threads older than this are not used and are dropped.
  std::uint64_t stage_ttl_ms = 30'000;
  // Dispatched jobs that receive no cmd.ack within this window are evicted from in_flight_
  // so a lost ack never stalls the queue after max_in_flight jobs. Set to 0 to disable.
  std::uint64_t in_flight_timeout_ms = 10'000;
  // Bounded memory of recently timed-out job IDs to distinguish late acks from unknown IDs.
  std::size_t max_timed_out_ids = 256;
  // `build_preview_refuse` of config.txt: reported to the Lua side by `cmd.refuse`.
  bool build_preview_refuse = false;
  // `build_wire` of config.txt: reported to the Lua side by `cmd.build_wire` (D-113).
  bool build_wire = false;
  // `build_costs` of config.txt: reported to the Lua side by `cmd.build_costs` (D-123).
  bool build_costs = false;
  // `build_native_forms` of config.txt: reported to the Lua side by `cmd.build_native_forms`
  // (D-166).
  bool build_native_forms = false;
  // `world_sums` of config.txt (D-112): the Lua side reads the world sums (`state.want`,
  // `state.report`). Off: `state.want` answers OFF and the Lua side stops asking.
  bool world_sums = false;
  // `auto_jobs` of config.txt (D-122): the mailbox of the test automation (`cmd.auto_*`).
  bool auto_jobs = false;
  // The world must be quiet (no command executed, no replay acknowledged) this long before the
  // Lua side is asked to read it.
  std::uint64_t world_settle_ms = 1000;
};

// The bridge settings that mf3\config.txt carries (stage_match, stage_ttl_ms,
// build_preview_refuse, world_sums).
[[nodiscard]] inline LuaBridgeConfig lua_bridge_config_from(const BridgeConfig& config) noexcept {
  LuaBridgeConfig out;
  out.stage_match = config.stage_match;
  out.stage_ttl_ms = config.stage_ttl_ms;
  out.build_preview_refuse = config.build_preview_refuse;
  out.build_wire = config.build_wire;
  out.build_costs = config.build_costs;
  out.build_native_forms = config.build_native_forms;
  out.world_sums = config.world_sums;
  out.auto_jobs = config.auto_jobs;
  return out;
}

struct LuaBridgeStats {
  std::uint64_t staged = 0;
  std::uint64_t stage_previews = 0;
  std::uint64_t stage_consumed = 0;
  std::uint64_t stage_mismatches = 0;
  // Diagnostics of the stage <-> Add matching (to read off a test with two threads in the log).
  std::uint64_t stage_cross_thread = 0;  // taken from a thread other than the Add caller (Latest)
  std::uint64_t stage_misses = 0;        // take_staged_cmd found nothing usable
  std::uint64_t stage_expired = 0;       // other-thread stages dropped for age (Latest)
  std::uint32_t last_staged_thread = 0;
  std::uint64_t last_staged_fingerprint = 0;  // FNV-1a 64 of the last staged payload
  std::uint32_t last_taken_thread = 0;        // the Add caller of the last successful take
  std::uint32_t last_taken_from_thread = 0;   // the thread that had staged it
  std::uint64_t last_taken_fingerprint = 0;
  std::uint32_t last_miss_thread = 0;  // the Add caller of the last miss
  std::uint64_t enqueued = 0;
  std::uint64_t dispatched = 0;
  std::uint64_t replayed_ok = 0;
  std::uint64_t replayed_fail = 0;
  std::uint64_t replayed_timeout = 0;
  std::uint64_t late_acks = 0;
  std::uint64_t pings = 0;
  std::size_t pending = 0;
  std::size_t in_flight = 0;
};

// What the sync session tells the Lua side about building (`cmd.refuse`): Inactive = no session
// that intercepts commands (a build is never refused), Intercept = commands are held and sent,
// Resync = a world reload is running (a build would be lost).
enum class SessionGate : std::uint8_t {
  Inactive,
  Intercept,
  Resync,
};

enum class AckStatus : std::uint8_t {
  Ok,
  TimedOut,
  NotFound,
};

class LuaBridge final : public mf3::sync::IRemoteCommandQueue {
 public:
  using ClockFn = std::function<std::uint64_t()>;
  static constexpr std::size_t kMaxReplayScopeDepth = 8;

  explicit LuaBridge(LuaBridgeConfig config = {}, ClockFn clock = {});

  // ---- Outbound staging (per calling thread) --------------------------------

  [[nodiscard]] core::Result<void> stage_cmd(std::uint32_t thread_id, std::uint16_t type_id,
                                             core::Bytes payload);

  // Buffers a build-tool hover/drag preview payload for `thread_id` without incrementing the
  // committed `staged` counter. Consumed only if CommandList::Add fires without a committed
  // stage_cmd entry (tools like streetBuilder that do not emit proposalPrepareForApply); when
  // consumed, the entry is promoted into both `staged` and `stage_consumed`.
  [[nodiscard]] core::Result<void> stage_preview(std::uint32_t thread_id, std::uint16_t type_id,
                                                 core::Bytes payload);

  // Consumes the staged payload for `thread_id` if its type_id matches `expected_type_id`.
  // Clears any mismatched stale stage and returns std::nullopt. In StageMatch::Latest mode a
  // thread without a usable stage takes the newest stage of the expected type that another
  // thread made (younger than stage_ttl_ms). A payload is single-use in both modes.
  [[nodiscard]] std::optional<core::Bytes> take_staged_cmd(std::uint32_t thread_id,
                                                           std::uint16_t expected_type_id);

  void clear_stage(std::uint32_t thread_id);

  // ---- Inbound replay queue (IRemoteCommandQueue) ---------------------------

  [[nodiscard]] core::Result<std::uint64_t> enqueue_replay(mf3::sync::ReplayJob job) override;

  // Queues a lockstep GameSetSpeed command to be replayed by the GUI state at `tick`, even when
  // `paused_` has just transitioned to false (so unpausing never stalls behind paused
  // updateScript).
  [[nodiscard]] bool enqueue_sim_control(mf3::core::Tick tick, bool paused, std::uint8_t speed);

  // Polls next pending replay job for `role` ("sim" skips `gui_only` jobs such as
  // WorldBuildProposal so they execute on the Main Thread; "gui" drains while paused or
  // anytime-allowed jobs such as sim-control and WorldBuildProposal).
  // Reaps timed-out in_flight_ entries first so lost acks cannot stall the queue.
  [[nodiscard]] std::optional<mf3::sync::ReplayJob> poll_replay(std::string_view role);

  // Per-tick stepping (D-161, det_tick_step=1). With a stepper the "sim" role takes a job only
  // when the stepper lets its tick run in the current script update (sim_replay_allowed), so a
  // remote command never runs inside an update of an earlier tick. Non-owning; null: off.
  void set_tick_stepper(const mf3::sync::TickStepper* stepper) noexcept {
    tick_stepper_.store(stepper, std::memory_order_release);
  }
  // True when no replay of a tick <= `tick` still has to reach CommandList::Add: no job that the
  // GUI role will take (builds, sim control, or any job while paused) is pending for such a tick
  // and none dispatched to the GUI role awaits its ack. The stepper releases a tick only then.
  [[nodiscard]] bool replays_settled(mf3::core::Tick tick) const;

  // Reports completion of a dispatched job_id, distinguishing late acks after timeout.
  [[nodiscard]] AckStatus ack_replay_status(std::uint64_t job_id, bool ok, std::string detail = {});

  // Convenience wrapper returning true iff ack_replay_status(...) == AckStatus::Ok.
  [[nodiscard]] bool ack_replay(std::uint64_t job_id, bool ok, std::string detail = {});

  // Evicts any in_flight_ jobs older than cfg_.in_flight_timeout_ms, recording failure
  // outcomes ("ack_timeout") so SyncRuntime can log them even if Lua stops polling.
  std::size_t reap_timed_out_in_flight();

  // Drains completed replay outcomes for SyncRuntime logging/diagnostics.
  [[nodiscard]] std::vector<mf3::sync::ReplayOutcome> take_outcomes();

  // Clears pending and in-flight replay jobs (called when session stops).
  void clear_pending();

  // ---- Session state & replay scope -----------------------------------------

  void set_paused(bool paused) noexcept { paused_.store(paused, std::memory_order_release); }
  [[nodiscard]] bool paused() const noexcept { return paused_.load(std::memory_order_acquire); }

  // Published by SyncRuntime (every pump, begin and stop); read by `cmd.refuse`.
  void set_session_gate(SessionGate gate) noexcept {
    session_gate_.store(gate, std::memory_order_release);
  }
  [[nodiscard]] SessionGate session_gate() const noexcept {
    return session_gate_.load(std::memory_order_acquire);
  }

  [[nodiscard]] std::uint64_t gui_heartbeats() const noexcept {
    return gui_heartbeats_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool consume_world_exit_request() noexcept {
    return world_exit_requested_.exchange(false, std::memory_order_acq_rel);
  }

  // Pushes / pops / force-resets mf3::sync::ReplayScope on the CURRENT thread (GUI replay).
  // ---- World sums (D-112) -----------------------------------------------------

  // The book that decides when the Lua side reads the world and keeps what it read; always
  // present, but `state.want` answers OFF unless config `world_sums=1`.
  [[nodiscard]] mf3::sync::WorldReportBook& world_book() noexcept { return world_book_; }
  [[nodiscard]] bool world_sums_enabled() const noexcept { return cfg_.world_sums; }
  // Null when world sums are off, so a sampler built on it adds no lanes.
  [[nodiscard]] mf3::sync::IWorldReportSource* world_report_source() noexcept {
    return cfg_.world_sums ? &world_book_ : nullptr;
  }
  // Command execution on the sync thread (local release or remote enqueue) counts as activity.
  void note_world_activity() noexcept { world_book_.note_activity(now_ms()); }
  [[nodiscard]] std::uint64_t clock_ms() const noexcept { return now_ms(); }

  [[nodiscard]] static bool begin_replay_scope_current_thread() noexcept;
  [[nodiscard]] static bool end_replay_scope_current_thread() noexcept;
  [[nodiscard]] static std::size_t reset_replay_scope_current_thread() noexcept;
  [[nodiscard]] static std::size_t replay_scope_depth_current_thread() noexcept;

  // ---- Framed IPC handler (prefix "cmd.") -----------------------------------

  [[nodiscard]] std::string handle_ipc(std::string_view body, std::uint32_t thread_id);

  [[nodiscard]] LuaBridgeStats stats() const;
  [[nodiscard]] std::string schema_fingerprint() const;

 private:
  struct StagedCommand {
    std::uint16_t type_id = 0;
    core::Bytes payload;
    std::uint64_t seq = 0;  // order of staging, across threads
    std::uint64_t staged_at_ms = 0;
    std::uint64_t fingerprint = 0;
  };

  struct PendingJob {
    mf3::sync::ReplayJob job;
    bool allow_gui_anytime = false;
    bool gui_only = false;
  };

  struct InFlightEntry {
    mf3::sync::ReplayJob job;
    std::uint64_t dispatched_at_ms = 0;
    // Dispatched to the GUI role, which replays through CommandList::Add (D-161 gate).
    bool via_add = false;
  };

  [[nodiscard]] std::uint64_t now_ms() const noexcept;
  std::size_t reap_timed_out_locked(std::uint64_t now);
  void record_timed_out_id_locked(std::uint64_t job_id);
  // Latest mode: drops the stages of threads other than `keep_thread` that exceeded the TTL.
  void purge_expired_stages_locked(std::uint64_t now, std::uint32_t keep_thread);

  LuaBridgeConfig cfg_;
  ClockFn clock_;
  std::atomic<bool> paused_{false};
  std::atomic<const mf3::sync::TickStepper*> tick_stepper_{nullptr};
  std::atomic<SessionGate> session_gate_{SessionGate::Inactive};
  std::atomic<std::uint64_t> gui_heartbeats_{0};
  std::atomic<bool> world_exit_requested_{false};

  mutable std::mutex mutex_;
  std::map<std::uint32_t, StagedCommand> staged_;
  std::map<std::uint32_t, StagedCommand> previews_;
  std::deque<PendingJob> pending_;
  std::map<std::uint64_t, InFlightEntry> in_flight_;
  std::deque<std::uint64_t> timed_out_order_;
  std::set<std::uint64_t> timed_out_ids_;
  std::vector<mf3::sync::ReplayOutcome> outcomes_;
  std::uint64_t next_job_id_ = 1;
  std::string schema_fp_;
  mf3::sync::WorldReportBook world_book_;
  AutoMailbox auto_mailbox_;

  std::uint64_t staged_count_ = 0;
  std::uint64_t preview_count_ = 0;
  std::uint64_t stage_consumed_ = 0;
  std::uint64_t stage_mismatches_ = 0;
  std::uint64_t stage_seq_ = 0;
  std::uint64_t stage_cross_thread_ = 0;
  std::uint64_t stage_misses_ = 0;
  std::uint64_t stage_expired_ = 0;
  std::uint32_t last_staged_thread_ = 0;
  std::uint64_t last_staged_fingerprint_ = 0;
  std::uint32_t last_taken_thread_ = 0;
  std::uint32_t last_taken_from_thread_ = 0;
  std::uint64_t last_taken_fingerprint_ = 0;
  std::uint32_t last_miss_thread_ = 0;
  std::uint64_t enqueued_ = 0;
  std::uint64_t dispatched_ = 0;
  std::uint64_t replayed_ok_ = 0;
  std::uint64_t replayed_fail_ = 0;
  std::uint64_t replayed_timeout_ = 0;
  std::uint64_t late_acks_ = 0;
  std::uint64_t pings_ = 0;
};

}  // namespace mf3::bridge
