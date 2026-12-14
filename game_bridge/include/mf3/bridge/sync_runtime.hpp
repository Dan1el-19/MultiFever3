#pragma once

// The lockstep stitch for one game process: owns the command gate, the deferral of Add,
// the session (host, client or loopback) and the SyncDriver, and is driven from the UI
// thread of the game (`pump`) and from the Add detour (`on_add`). Portable: all game
// access goes through ISyncEnv, IAddOriginal, ReadFn and WriteFn.
//
// Threads. `on_add` runs on whichever thread calls Add (the UI thread, in practice) and
// only touches the gate and the deferral store, which lock. Everything else, session and
// driver included, runs inside `pump` on ONE thread: the UI thread, the one Add must be
// called from, because executing a command releases the original Add.
//
// Lifecycle: WaitingForWorld (until the GameTime counter is readable and, where there is an
// update heartbeat, the world runs) -> Connecting (host: waits for the client, join:
// connects) -> Running -> Stopped. In Stopped the gate is back in pass-through and every
// pending command is released into the game (discarded when the world is gone), so the game
// goes on as single player. One loaded world gets at most one session: Stopped lasts until
// that world is gone and another one runs, then the lifecycle starts again. Without an
// update heartbeat worlds cannot be told apart and Stopped is final.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "mf3/bridge/autosave_writer.hpp"
#include "mf3/bridge/config.hpp"
#include "mf3/bridge/deferred_add.hpp"
#include "mf3/bridge/flight_dump.hpp"
#include "mf3/bridge/handshake_hashes.hpp"
#include "mf3/bridge/lua_bridge.hpp"
#include "mf3/bridge/menu_session.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/bridge/sync_ports.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/net/session.hpp"
#include "mf3/net/tcp_transport.hpp"
#include "mf3/sync/autosave.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/lua_replay.hpp"
#include "mf3/sync/sync_driver.hpp"
#include "mf3/sync/world_sums.hpp"

namespace mf3::bridge {

// One-line stage summaries of a finished resync for bridge.log (one per side, same `tid`).
// `uncompressed_bytes` is the save size announced in RESYNC_START. Fields are `key=value`
// pairs; *_ms are wall-clock stage durations, the rate fields are derived (bytes per second of
// the stage they belong to, 0 when the stage took under 1 ms).
[[nodiscard]] std::string format_host_resync_summary(const mf3::net::HostResyncCompleted& done,
                                                     std::uint64_t uncompressed_bytes);
[[nodiscard]] std::string format_client_resync_summary(const mf3::net::ClientResyncCompleted& done,
                                                       std::uint64_t uncompressed_bytes);

struct SyncOptions {
  SyncMode mode = SyncMode::Loopback;
  std::string address = "127.0.0.1";
  std::uint16_t port = 27150;
  bool intercept = false;  // host / join; loopback always intercepts
  // Defer and send every command as an opaque ticket (loopback does so always). With a
  // remote peer that peer cannot run them: for tests only.
  bool opaque_commands = false;
  std::uint32_t steps_per_tick_1x = 1;
  std::uint32_t input_delay_ticks = 2;
  std::uint32_t tick_rate_hz = 5;
  std::uint32_t sum_interval_ticks = 25;
  // Hand the black box to the dumper every this many ticks (5 Hz: 300 = a minute), so a
  // crash leaves a file; 0: only at the end of the session. Needs a dumper.
  std::uint32_t flight_dump_every_ticks = 300;
  std::size_t max_cmd_data_bytes = 0;  // host policy limit per command; 0: the protocol's
  std::uint32_t game_build = 40444;
  std::uint32_t mf3_version = 0x00000100U;
  mf3::net::SimControlPolicy sim_control_policy = mf3::net::SimControlPolicy::Anyone;
  mf3::sync::TimeMs speed_dedupe_ms = 1000;
  // Optional C++ <-> Lua command bridge (non-owning; must outlive SyncRuntime).
  LuaBridge* lua_bridge = nullptr;
  // Per-tick stepping of the world (D-161, det_tick_step=1): the session's ticks hand their
  // update budget to the Simulation Thread through this stepper. Null: the game runs free.
  // Non-owning; must outlive SyncRuntime.
  mf3::sync::TickStepper* tick_stepper = nullptr;
  // How long a missing counter or silent heartbeat may persist before treating the world as
  // unloaded (0 = disabled).
  mf3::sync::TimeMs world_gone_timeout_ms = 3000;
  // Optional v1 full-save resync dependencies (non-owning; must outlive SyncRuntime).
  mf3::core::ISaveProvider* save_provider = nullptr;
  const mf3::core::ISha256* resync_sha256 = nullptr;
  SaveBridgeChannel* save_bridge_channel = nullptr;
  // `unpause_to_start=1` (D-165): a world that waits for its start gate on a paused game gets one
  // GameSetSpeed(1) (PausedStartAssist). Needs the Lua bridge; default off.
  bool unpause_to_start = false;
  bool auto_resync_on_desync = true;
  // resync_debug=1: `resync.force_desync` is allowed (otherwise "ERR:debug_disabled").
  bool allow_force_desync = false;
  // cmd_timing=1 (D-159): log every executed command of a bundle ("sync: cmd exec ...", with the
  // sender's wait) and every successful Lua replay ("sync: lua replay done ..."), so that the
  // report of the v1 acceptance measurement (tools/mf3_v1_report.py) can pair an action with its
  // execution on the other peer. Off: these lines are not written.
  bool cmd_timing = false;
  mf3::sync::TimeMs manual_resync_cooldown_ms = 0;
  // Digests of the handshake (host / join). Null: all three are zero on both sides, i.e.
  // nothing is verified (tests). With a source the session starts only when it is Ready, and
  // a Failed source stops the session (fail-closed). Non-owning; must outlive SyncRuntime.
  IHandshakeHashSource* hash_source = nullptr;
  // Synchronised autosave (docs/AUTOSAVE_DESIGN.md P1). Needs host / join with intercept and
  // `save_bridge_channel` (it saves through it); otherwise it stays off and says so in the log.
  bool autosave = false;
  mf3::sync::AutosaveConfig autosave_config;
  // File stem tag and save folder of the autosave writer (SaveChannelAutosaveWriter options). An
  // empty folder switches the check of the written file off (tests with a fake driver).
  std::string autosave_tag;
  std::filesystem::path autosave_save_dir;
  // How long the written file may lag behind the game's "saved" callback (see the writer).
  std::uint32_t autosave_verify_timeout_ms = 3000;
  // Network idle timeout while autosave is on: the UI thread is blocked during a save (12-16 s on
  // a big world), so the default 10 s would drop the peer. 0 keeps the net default.
  mf3::sync::TimeMs autosave_idle_timeout_ms = 60'000;
  // Take the sockets from here instead of TCP (tests): host / join side of one link.
  std::unique_ptr<mf3::core::ITransport> prepared_stream;
  // sync=menu: where the started lobby session comes from (non-owning; must outlive the runtime).
  // Without one the runtime stops at the first world ("no lobby").
  IMenuSessionSource* menu_sessions = nullptr;
};

// The session configurations the runtime uses for `sync=host` / `sync=join`; `sync=menu` gives the
// same ones to the lobby, which creates the session (max_clients, timeouts, tick rate, digests).
[[nodiscard]] mf3::net::HostConfig session_host_config(const SyncOptions& opt,
                                                       const HandshakeHashes& hashes);
[[nodiscard]] mf3::net::ClientConfig session_client_config(const SyncOptions& opt,
                                                           const HandshakeHashes& hashes);

enum class RuntimeState : std::uint8_t { WaitingForWorld, Connecting, Running, Stopped };

struct RuntimeStatus {
  RuntimeState state = RuntimeState::WaitingForWorld;
  std::optional<mf3::core::Tick> last_tick;
  mf3::sync::GateStats gate;
  DeferredStats deferred;
  std::size_t pending = 0;
};

class SyncRuntime {
 public:
  using CurrentThreadFn = UiThreadClassifier::CurrentThreadFn;

  SyncRuntime(SyncOptions options, ISyncEnv& env, IAddOriginal& original, ReadFn read,
              WriteFn write, CurrentThreadFn current_thread);
  ~SyncRuntime();
  SyncRuntime(const SyncRuntime&) = delete;
  SyncRuntime& operator=(const SyncRuntime&) = delete;
  SyncRuntime(SyncRuntime&&) = delete;
  SyncRuntime& operator=(SyncRuntime&&) = delete;

  void set_ui_thread(std::uint32_t id) noexcept { classifier_.set_ui_thread(id); }

  // Where the black box goes when the session ends (`stop`, which a halt on a desync also
  // goes through): a copy is handed over, the disk is written by the dumper's own thread.
  // Not owned; must outlive the runtime. Set before the first pump.
  void set_flight_dumper(FlightDumper* dumper) noexcept { dumper_ = dumper; }

  // The game is closing (UI thread): writes the black box now, on this thread, because the
  // process will not wait for a worker. Unchanged content is not written again.
  void dump_flight_now(std::string_view reason) noexcept;

  // The Add detour asks here. Never throws.
  [[nodiscard]] mf3::sync::Verdict on_add(const AddCall& call) noexcept;

  // UI thread only; `now` is a monotonic clock in milliseconds. Never throws.
  void pump(mf3::sync::TimeMs now) noexcept;

  // Ends the session now (UI thread). Pending commands run in the game unless the world has
  // already unloaded (`world_unloaded`), in which case they are discarded safely without calling
  // CommandList::Add.
  void stop(std::string_view reason, bool world_unloaded = false) noexcept;

  // Thread-safe resync controls (safe from GUI/Lua IPC thread or UI thread).
  [[nodiscard]] std::string request_manual_resync(std::string_view reason = "manual") noexcept;
  [[nodiscard]] std::string request_force_desync() noexcept;
  [[nodiscard]] std::string resync_status() const noexcept;

  [[nodiscard]] RuntimeStatus status() const;
  [[nodiscard]] const GameClock& clock() const noexcept { return clock_; }
  [[nodiscard]] const UiThreadClassifier& classifier() const noexcept { return classifier_; }
  [[nodiscard]] const DeferredExecutor& executor() const noexcept { return executor_; }
  [[nodiscard]] const mf3::sync::HybridCommandExecutor& hybrid_executor() const noexcept {
    return hybrid_executor_;
  }
  [[nodiscard]] DeferredStore& store() noexcept { return store_; }
  [[nodiscard]] mf3::sync::CommandGate& gate() noexcept { return gate_; }
  [[nodiscard]] const mf3::sync::FlightRecorder& recorder() const noexcept { return recorder_; }
  // The session objects, for diagnostics and tests (null until the session exists).
  [[nodiscard]] mf3::net::LockstepHost* host() noexcept { return host_.get(); }
  [[nodiscard]] mf3::net::LockstepClient* client() noexcept { return client_.get(); }

 private:
  [[nodiscard]] mf3::sync::ICommandExecutor& active_executor() noexcept;
  // Saves of this process that block the UI thread: local ones plus synchronised autosaves.
  [[nodiscard]] std::uint64_t local_saves_total();
  [[nodiscard]] bool check_world_lifecycle(mf3::sync::TimeMs now);
  [[nodiscard]] std::optional<WorldExitReason> observe_world(mf3::sync::TimeMs now,
                                                             const WorldSnapshot& snap,
                                                             bool resyncing);
  void watch_for_next_world(mf3::sync::TimeMs now);
  void rearm();
  void install_control_handlers() noexcept;
  void set_state(RuntimeState next) noexcept;
  void pump_world(mf3::sync::TimeMs now);
  void assist_paused_start(mf3::sync::TimeMs now, bool waiting);
  void report_wait(mf3::sync::TimeMs now, WorldWaitReason reason, const WorldSnapshot& snap,
                   std::optional<std::int64_t> counter);
  void pump_connecting(mf3::sync::TimeMs now);
  void pump_running(mf3::sync::TimeMs now);
  // Tells the Lua bridge whether builds go through (cmd.refuse, build_preview_refuse).
  void publish_session_gate(bool resyncing) noexcept;
  void start_loopback();
  void start_host();
  void start_join(mf3::sync::TimeMs now);
  // sync=menu: takes the started lobby session, if there is one, and runs it (true when adopted).
  [[nodiscard]] bool adopt_menu_session();
  // The role of the current session: opt_.mode, except in sync=menu, where it is Menu until a
  // lobby session is adopted and then Host or Join. Read by the control handlers on other threads.
  [[nodiscard]] SyncMode mode() const noexcept { return mode_.load(std::memory_order_acquire); }
  void begin_driver();
  [[nodiscard]] bool poll_handshake_hashes();
  void attach_autosave();
  void log_autosave_status(mf3::sync::TimeMs now);
  [[nodiscard]] bool autosave_possible() const noexcept;
  void handle(const mf3::sync::SyncEvent& event);
  void log_status(mf3::sync::TimeMs now);
  void dump_flight_periodically();
  void say(const std::string& line) noexcept;

  SyncOptions opt_;
  ISyncEnv& env_;
  ReadFn read_;
  DeferredStore store_;
  UiThreadClassifier classifier_;
  NativeCommandEncoder encoder_;
  DeferredExecutor executor_;
  mf3::sync::HybridCommandExecutor hybrid_executor_;
  // World sums on (D-112): every executed command counts as activity for the report book.
  std::optional<mf3::sync::ActivityExecutor> activity_executor_;
  GameClock clock_;
  mf3::sync::WorldSumSampler sampler_;
  WorldLifecycleMonitor world_monitor_;
  WorldStartGate start_gate_;
  WorldWaitLog wait_log_;
  PausedStartAssist unpause_assist_;
  std::uint64_t local_saves_baseline_ = 0;  // saves of earlier sessions: no grace for them
  mf3::sync::CommandGate gate_;
  mf3::sync::FlightRecorder recorder_;
  std::unique_ptr<SaveChannelAutosaveWriter> autosave_writer_;
  std::unique_ptr<mf3::sync::AutosaveController> autosave_;
  FlightDumper* dumper_ = nullptr;
  std::uint32_t session_number_ = 1;  // session in this process, 1-based; rearm() increments
  std::optional<mf3::core::Tick> next_flight_dump_;
  std::optional<mf3::core::Tick> last_tick_;

  std::atomic<SyncMode> mode_{SyncMode::Off};
  bool menu_wait_logged_ = false;  // sync=menu: "waiting for the lobby session" said once
  RuntimeState state_ = RuntimeState::WaitingForWorld;
  std::atomic<RuntimeState> atomic_state_{RuntimeState::WaitingForWorld};
  std::atomic<bool> in_resync_{false};
  bool in_pump_ = false;
  bool world_gone_ = false;  // Stopped: the world of that session has been unloaded
  std::optional<std::uint64_t> stopped_world_generation_;
  std::optional<mf3::sync::TimeMs> next_attempt_;
  std::optional<mf3::sync::TimeMs> last_status_;
  bool autosave_silence_warned_ = false;
  bool begun_ = false;
  std::uint32_t connect_attempts_ = 0;

  mutable std::mutex control_mutex_;
  bool pending_manual_resync_ = false;
  std::string pending_manual_resync_reason_;
  std::optional<mf3::sync::TimeMs> last_resync_completed_ms_;
  std::optional<mf3::sync::TimeMs> last_pump_ms_;
  std::uint64_t resync_started_count_ = 0;
  std::uint64_t resync_completed_count_ = 0;
  std::uint64_t resync_failed_count_ = 0;
  // Pump thread only: size announced by the RESYNC_START of the resync in progress (log).
  std::uint64_t resync_uncompressed_bytes_ = 0;

  std::unique_ptr<mf3::net::TcpListener> listener_;
  std::unique_ptr<mf3::net::LockstepHost> host_;
  std::unique_ptr<mf3::net::LockstepClient> client_;
  bool client_loaded_ = false;
  HandshakeHashes hashes_;
  bool hashes_ready_ = false;
  bool hashes_wait_logged_ = false;
  std::unique_ptr<mf3::sync::SyncDriver> driver_;
};

}  // namespace mf3::bridge
