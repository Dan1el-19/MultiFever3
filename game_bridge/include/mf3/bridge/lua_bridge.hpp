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

#include "mf3/core/types.hpp"
#include "mf3/sync/lua_replay.hpp"

namespace mf3::bridge {

struct LuaBridgeConfig {
  std::size_t max_replay_queue = 256;
  std::size_t max_in_flight = 64;
  std::size_t max_outcomes = 256;
  std::size_t max_staged_threads = 32;
  // Dispatched jobs that receive no cmd.ack within this window are evicted from in_flight_
  // so a lost ack never stalls the queue after max_in_flight jobs. Set to 0 to disable.
  std::uint64_t in_flight_timeout_ms = 10'000;
  // Bounded memory of recently timed-out job IDs to distinguish late acks from unknown IDs.
  std::size_t max_timed_out_ids = 256;
};

struct LuaBridgeStats {
  std::uint64_t staged = 0;
  std::uint64_t stage_consumed = 0;
  std::uint64_t stage_mismatches = 0;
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

  // Consumes the staged payload for `thread_id` if its type_id matches `expected_type_id`.
  // Clears any mismatched stale stage and returns std::nullopt.
  [[nodiscard]] std::optional<core::Bytes> take_staged_cmd(std::uint32_t thread_id,
                                                           std::uint16_t expected_type_id);

  void clear_stage(std::uint32_t thread_id);

  // ---- Inbound replay queue (IRemoteCommandQueue) ---------------------------

  [[nodiscard]] core::Result<std::uint64_t> enqueue_replay(mf3::sync::ReplayJob job) override;

  // Queues a lockstep GameSetSpeed command to be replayed by the GUI state at `tick`, even when
  // `paused_` has just transitioned to false (so unpausing never stalls behind paused
  // updateScript).
  [[nodiscard]] bool enqueue_sim_control(mf3::core::Tick tick, bool paused, std::uint8_t speed);

  // Polls next pending replay job for `role` ("sim" always; "gui" while paused or for
  // sim-control jobs flagged `allow_gui_anytime`).
  // Reaps timed-out in_flight_ entries first so lost acks cannot stall the queue.
  [[nodiscard]] std::optional<mf3::sync::ReplayJob> poll_replay(std::string_view role);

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

  [[nodiscard]] std::uint64_t gui_heartbeats() const noexcept {
    return gui_heartbeats_.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool consume_world_exit_request() noexcept {
    return world_exit_requested_.exchange(false, std::memory_order_acq_rel);
  }

  // Pushes / pops / force-resets mf3::sync::ReplayScope on the CURRENT thread (GUI replay).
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
  };

  struct PendingJob {
    mf3::sync::ReplayJob job;
    bool allow_gui_anytime = false;
  };

  struct InFlightEntry {
    mf3::sync::ReplayJob job;
    std::uint64_t dispatched_at_ms = 0;
  };

  [[nodiscard]] std::uint64_t now_ms() const noexcept;
  std::size_t reap_timed_out_locked(std::uint64_t now);
  void record_timed_out_id_locked(std::uint64_t job_id);

  LuaBridgeConfig cfg_;
  ClockFn clock_;
  std::atomic<bool> paused_{false};
  std::atomic<std::uint64_t> gui_heartbeats_{0};
  std::atomic<bool> world_exit_requested_{false};

  mutable std::mutex mutex_;
  std::map<std::uint32_t, StagedCommand> staged_;
  std::deque<PendingJob> pending_;
  std::map<std::uint64_t, InFlightEntry> in_flight_;
  std::deque<std::uint64_t> timed_out_order_;
  std::set<std::uint64_t> timed_out_ids_;
  std::vector<mf3::sync::ReplayOutcome> outcomes_;
  std::uint64_t next_job_id_ = 1;
  std::string schema_fp_;

  std::uint64_t staged_count_ = 0;
  std::uint64_t stage_consumed_ = 0;
  std::uint64_t stage_mismatches_ = 0;
  std::uint64_t enqueued_ = 0;
  std::uint64_t dispatched_ = 0;
  std::uint64_t replayed_ok_ = 0;
  std::uint64_t replayed_fail_ = 0;
  std::uint64_t replayed_timeout_ = 0;
  std::uint64_t late_acks_ = 0;
  std::uint64_t pings_ = 0;
};

}  // namespace mf3::bridge
