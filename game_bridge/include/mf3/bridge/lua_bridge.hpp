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
#include <map>
#include <mutex>
#include <optional>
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
};

struct LuaBridgeStats {
  std::uint64_t staged = 0;
  std::uint64_t stage_consumed = 0;
  std::uint64_t stage_mismatches = 0;
  std::uint64_t enqueued = 0;
  std::uint64_t dispatched = 0;
  std::uint64_t replayed_ok = 0;
  std::uint64_t replayed_fail = 0;
  std::uint64_t pings = 0;
  std::size_t pending = 0;
  std::size_t in_flight = 0;
};

class LuaBridge final : public mf3::sync::IRemoteCommandQueue {
 public:
  static constexpr std::size_t kMaxReplayScopeDepth = 8;

  explicit LuaBridge(LuaBridgeConfig config = {}) noexcept : cfg_(config) {}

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

  // Polls next pending replay job for `role` ("sim" always; "gui" only while paused).
  [[nodiscard]] std::optional<mf3::sync::ReplayJob> poll_replay(std::string_view role);

  // Reports completion of a dispatched job_id. Returns false if job_id is unknown.
  [[nodiscard]] bool ack_replay(std::uint64_t job_id, bool ok, std::string detail = {});

  // Drains completed replay outcomes for SyncRuntime logging/diagnostics.
  [[nodiscard]] std::vector<mf3::sync::ReplayOutcome> take_outcomes();

  // Clears pending and in-flight replay jobs (called when session stops).
  void clear_pending();

  // ---- Session state & replay scope -----------------------------------------

  void set_paused(bool paused) noexcept { paused_.store(paused, std::memory_order_release); }
  [[nodiscard]] bool paused() const noexcept { return paused_.load(std::memory_order_acquire); }

  // Pushes / pops an mf3::sync::ReplayScope on the CURRENT thread (for "gui" replay).
  [[nodiscard]] static bool begin_replay_scope_current_thread() noexcept;
  [[nodiscard]] static bool end_replay_scope_current_thread() noexcept;

  // ---- Framed IPC handler (prefix "cmd.") -----------------------------------

  [[nodiscard]] std::string handle_ipc(std::string_view body, std::uint32_t thread_id);

  [[nodiscard]] LuaBridgeStats stats() const;
  [[nodiscard]] std::string schema_fingerprint() const;

 private:
  struct StagedCommand {
    std::uint16_t type_id = 0;
    core::Bytes payload;
  };

  LuaBridgeConfig cfg_;
  std::atomic<bool> paused_{false};

  mutable std::mutex mutex_;
  std::map<std::uint32_t, StagedCommand> staged_;
  std::deque<mf3::sync::ReplayJob> pending_;
  std::map<std::uint64_t, mf3::sync::ReplayJob> in_flight_;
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
  std::uint64_t pings_ = 0;
};

}  // namespace mf3::bridge
