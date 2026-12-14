#pragma once

// The game side of the lockstep stitch (sync/include/mf3/sync/ports.hpp) as far as it can
// be built on what is known about build 40444. Portable: the game is reached through
// ISyncEnv, ReadFn and DeferredStore, so all of it is tested without the game.
//
// What is NOT here (needs a bridge to the game's Lua or more reverse engineering, see
// docs/SYNC_DESIGN.md §11): encoding a command into the codec of mod/mf3_codec, executing a
// command that came from another peer, freezing the simulation and stepping it exactly.

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/bridge/deferred_add.hpp"
#include "mf3/sync/ports.hpp"
#include "mf3/sync/tick_pacing.hpp"
#include "mf3/sync/tick_stepper.hpp"

namespace mf3::bridge {

class LuaBridge;

// Command variant index of GameSetSpeed (command_layer_40444.md §3); data: int32 speedup at 0.
constexpr std::uint8_t kGameSetSpeedType = 17;

struct WorldSnapshot {
  std::optional<std::int64_t> update_count;
  std::optional<std::int64_t> tick_count;
  std::optional<std::int64_t> world_entity;
  std::uint64_t update_calls = 0;
  bool has_update_calls = false;
  // Populated when Hook 2 (`det_sim_step=1`) is active (Method A lifecycle).
  bool has_world_lifecycle = false;
  bool world_active = false;
  std::uint64_t world_generation = 0;
  std::uint64_t world_stop_count = 0;
};

// What the runtime needs from the process around it.
class ISyncEnv {
 public:
  virtual ~ISyncEnv() = default;
  // GameTime.updateCount of the world, nothing when it cannot be read (no world, counter
  // not learned yet). Must be callable from the UI thread.
  [[nodiscard]] virtual std::optional<std::int64_t> update_count() noexcept = 0;
  [[nodiscard]] virtual WorldSnapshot world_snapshot() noexcept {
    WorldSnapshot snap;
    snap.update_count = update_count();
    return snap;
  }
  virtual void log(std::string_view line) noexcept = 0;
  // The session's world nonce, once it is known (for the reseeding of the Lua generators).
  virtual void world_nonce(std::uint64_t /*nonce*/) noexcept {}
};

// Player input comes from the UI thread (the spike saw every Add there, 14 of 14);
// whatever calls Add from another thread is not player input and passes through, counted.
// Until the UI thread is known every command counts as the player's (the conservative side).
class UiThreadClassifier final : public mf3::sync::IOriginClassifier {
 public:
  using CurrentThreadFn = std::uint32_t (*)() noexcept;

  explicit UiThreadClassifier(CurrentThreadFn current) noexcept : current_(current) {}

  void set_ui_thread(std::uint32_t id) noexcept { ui_.store(id, std::memory_order_release); }
  [[nodiscard]] std::uint32_t ui_thread() const noexcept {
    return ui_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::uint64_t other_thread_calls() const noexcept {
    return other_.load(std::memory_order_relaxed);
  }

  [[nodiscard]] mf3::sync::Origin classify(mf3::sync::EntryPoint entry,
                                           const AddCall& call) noexcept override;

 private:
  CurrentThreadFn current_;
  std::atomic<std::uint32_t> ui_{0};
  std::atomic<std::uint64_t> other_{0};
};

enum class EncoderMode : std::uint8_t {
  // Only what can be sent without a codec: GameSetSpeed (as a speed change). Every other
  // command is refused (EncodeFailed), i.e. suppressed and reported, never run locally.
  Strict,
  // Every command is deferred and sent as an opaque ticket {type, token}. Meaningful only
  // when nobody else executes the bundle (loopback): it tests the deferral.
  Opaque,
};

class LuaBridge;

class NativeCommandEncoder final : public mf3::sync::ICommandEncoder {
 public:
  using CurrentThreadFn = UiThreadClassifier::CurrentThreadFn;

  NativeCommandEncoder(DeferredStore& store, ReadFn read, EncoderMode mode,
                       LuaBridge* bridge = nullptr,
                       CurrentThreadFn current_thread = nullptr) noexcept
      : store_(store), read_(read), mode_(mode), bridge_(bridge), current_thread_(current_thread) {}

  // Strict mode refuses a command that the Lua capture did not stage with Errc::NotFound (the
  // command was not made and sent through the wrapped api.cmd) and anything else it cannot
  // read with Errc::BadValue. Neither is sent or executed anywhere: the gate suppresses it.
  [[nodiscard]] mf3::core::Result<mf3::sync::Encoded> encode(const AddCall& call,
                                                             std::uint8_t type) override;

  // A ScriptingSendEvent refused for want of a capture leaves a note with the event's names
  // (`event file="..." id="..." name="..."`), oldest first, at most kMaxRefusalNotes; the
  // runtime appends the note to the drop line it logs. Thread safe (the encoder runs on the UI
  // thread inside Add, the runtime logs on its own thread).
  static constexpr std::size_t kMaxRefusalNotes = 16;
  [[nodiscard]] std::optional<std::string> take_refusal_note(std::uint8_t type);

 private:
  void note_refusal(const AddCall& call, std::uint8_t type);

  DeferredStore& store_;
  ReadFn read_;
  EncoderMode mode_;
  LuaBridge* bridge_ = nullptr;
  CurrentThreadFn current_thread_ = nullptr;
  std::mutex notes_mutex_;
  std::deque<std::pair<std::uint8_t, std::string>> notes_;
};

// Runs the commands of a bundle. A local one releases its deferred Add; one that came from
// another peer cannot be rebuilt yet (no bridge to the codec) and fails, which the driver
// folds into the exec digest, so it ends as a detected desync, not silently.
class DeferredExecutor final : public mf3::sync::ICommandExecutor {
 public:
  explicit DeferredExecutor(DeferredStore& store) noexcept : store_(store) {}

  [[nodiscard]] mf3::core::Result<void> execute(const mf3::core::BundleCmd& cmd,
                                                const mf3::sync::ExecContext& ctx) override;

  [[nodiscard]] std::uint64_t remote_refused() const noexcept { return remote_refused_; }

 private:
  DeferredStore& store_;
  std::uint64_t remote_refused_ = 0;
};

// The mapping of lockstep ticks onto the game's clock, as far as it is a measurement.
//
// A tick is a round of the session and is NOT the game's update counter: while the game is
// paused the counter stands still and the ticks go on (5 Hz), so commands of a paused tick
// run at once, in the order of the sequencer. The game is not frozen or stepped by mf3
// yet (free running), so a tick does not wait for the game: steps_finished() is always true.
// Outside a pause every tick expects `steps` more updates; at the start of each such tick
// the clock records how far the real counter is from the expected one (the drift), which
// calibrates steps_per_tick_1x and shows how far free running is from lockstep.
class GameClock final : public mf3::sync::IGameControl, public mf3::sync::IStateSampler {
 public:
  static constexpr std::uint64_t kLogEverySteppedTicks = 25;

  explicit GameClock(ISyncEnv& env, LuaBridge* bridge = nullptr) noexcept
      : env_(env), bridge_(bridge) {}

  void freeze() override;
  [[nodiscard]] mf3::core::Result<void> begin_steps(std::uint64_t steps) override;
  // With a tick stepper (D-161) the tick's steps are queued for the Simulation Thread and the
  // next tick waits until they are granted; without one the game runs free (as before).
  [[nodiscard]] mf3::core::Result<void> begin_steps_at(mf3::core::Tick tick,
                                                       std::uint64_t steps) override;
  [[nodiscard]] bool steps_finished() const override;
  [[nodiscard]] bool steps_idle_ticks() const override;
  // Per-tick stepping (det_tick_step=1). Non-owning; must outlive the clock. The clock engages
  // the stepper at freeze() (session start, resync) and disengages it at reset().
  void set_tick_stepper(mf3::sync::TickStepper* stepper) noexcept { stepper_ = stepper; }
  [[nodiscard]] bool stepping() const noexcept {
    return stepper_ != nullptr && stepper_->engaged();
  }
  // The session is alive (every pump): keeps the stepper's orphan guard quiet.
  void note_alive() noexcept {
    if (stepper_ != nullptr) stepper_->note_alive();
  }
  // The session ends: the world belongs to the game again.
  void stop_stepping() noexcept {
    if (stepper_ != nullptr) stepper_->disengage();
  }
  void show_sim_state(bool paused, std::uint8_t speed) override;
  void show_sim_state_at(mf3::core::Tick tick, bool paused, std::uint8_t speed) override;
  void set_apply_sim_state(bool enabled) noexcept { apply_sim_state_ = enabled; }
  [[nodiscard]] bool apply_sim_state() const noexcept { return apply_sim_state_; }

  // kLaneSimTick: the updates the session has asked for, the same on every peer by
  // construction (the observed counter is not: the game is free running).
  [[nodiscard]] std::vector<mf3::core::SumEntry> sample(mf3::core::Tick tick) override;

  [[nodiscard]] std::uint64_t expected_updates() const noexcept { return expected_; }
  [[nodiscard]] std::uint64_t stepped_ticks() const noexcept { return stepped_ticks_; }
  [[nodiscard]] std::optional<std::int64_t> last_drift() const noexcept { return last_drift_; }
  [[nodiscard]] std::int64_t max_abs_drift() const noexcept { return max_abs_drift_; }
  // The counter went backwards: another world was loaded, the session is void.
  [[nodiscard]] bool world_changed() const noexcept { return world_changed_; }
  // Resets counter baseline after a resync reload so the reloaded save starts cleanly.
  void clear_world_changed() noexcept;
  // Back to the state of a new object: a new session counts from zero, like its peers.
  void reset() noexcept;
  // Arms a one-shot perturbation added to the next sampled kLaneSimTick digest (for testing
  // auto-resync).
  void inject_one_shot_desync_offset(std::uint64_t delta = 1) noexcept;
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t speed() const noexcept { return speed_; }

 private:
  ISyncEnv& env_;
  LuaBridge* bridge_ = nullptr;
  mf3::sync::TickStepper* stepper_ = nullptr;
  [[nodiscard]] std::function<bool(mf3::core::Tick)> settled_fn() const;
  bool apply_sim_state_ = false;
  bool sim_state_started_ = false;
  std::optional<std::int64_t> base_;
  std::optional<std::int64_t> last_seen_;
  std::uint64_t expected_ = 0;
  std::uint64_t stepped_ticks_ = 0;
  std::optional<std::int64_t> last_drift_;
  std::int64_t max_abs_drift_ = 0;
  bool world_changed_ = false;
  bool paused_ = false;
  std::uint8_t speed_ = 1;
  std::atomic<std::uint64_t> pending_desync_offset_{0};
};

enum class WorldExitReason : std::uint8_t {
  ExplicitExit,
  UpdateCountRewound,
  TickCountRewound,
  WorldEntityChanged,
  CounterUnreadableTimeout,
  HeartbeatTimeout,
  WorldStopped,
  WorldGenerationChanged,
};

[[nodiscard]] const char* world_exit_reason_name(WorldExitReason reason) noexcept;

struct WorldLifecycleConfig {
  mf3::sync::TimeMs gone_timeout_ms = 3000;
  mf3::sync::TimeMs max_silent_step_ms = 250;
  mf3::sync::TimeMs save_grace_ms = 30'000;
};

// Tells a running world from one that is only loading, or gone. [GRA] A2 commands.log
// (2026-12-04, build 40444): the script update is called once while a world loads and then
// not for 11 s; while the world runs it is called about every 200 ms, paused or not. The
// published counter stays readable through the load and in the main menu, so it alone does
// not say that a world is running. The gate is open once calls have kept coming for
// `min_span_ms` with no gap above `max_gap_ms`.
class WorldStartGate {
 public:
  explicit WorldStartGate(mf3::sync::TimeMs min_span_ms = 1000,
                          mf3::sync::TimeMs max_gap_ms = 1000) noexcept
      : min_span_ms_(min_span_ms), max_gap_ms_(max_gap_ms) {}

  void reset() noexcept;
  // `update_calls` is the cumulative count of the script update; true while the gate is open.
  [[nodiscard]] bool observe(mf3::sync::TimeMs now, std::uint64_t update_calls) noexcept;

 private:
  mf3::sync::TimeMs min_span_ms_;
  mf3::sync::TimeMs max_gap_ms_;
  std::optional<std::uint64_t> last_calls_;
  std::optional<mf3::sync::TimeMs> streak_start_;
  mf3::sync::TimeMs last_advance_ = 0;
};

// Why a runtime that waits for a world has not started its session yet, as one bridge.log line.
// [GRA] 2026-12-09 (comment on PR 37): a join that loaded a save written while paused started
// its session only once the game was set to 1x; the cause is not known ([HYPOTHESIS]: the
// script update stays silent in a world loaded paused, so WorldStartGate never opens, while the
// GUI keeps polling). The line gives the inputs of the gate so the next run tells the cases
// apart. It is returned at most every `every_ms`, and only when something in it changed, so a
// game left in the main menu writes it once.
enum class WorldWaitReason : std::uint8_t {
  NoCounter,        // the simulation counter cannot be read (main menu, no world)
  LifecycleIdle,    // Method A lifecycle says no world is active
  NoUpdateStreak,   // the script update has not kept coming for the gate's span
  HandshakeHashes,  // the gate is open; the handshake digests are not ready yet
};

[[nodiscard]] const char* world_wait_reason_name(WorldWaitReason reason) noexcept;

struct WorldWaitInputs {
  WorldWaitReason reason = WorldWaitReason::NoCounter;
  std::optional<std::int64_t> counter;
  bool has_update_calls = false;
  std::uint64_t update_calls = 0;
  bool has_gui = false;  // a Lua bridge is there to count the GUI polls
  std::uint64_t gui_heartbeats = 0;
};

// Starts a world that was saved paused (D-165, `unpause_to_start=1`, default off).
// [GRA] 2026-12-13 (large-save lobby runs, `V_large_lobby`): a save stored while paused loads
// paused, the start gate never opens (`waiting for the world reason=no_counter`) and neither
// instance takes the lobby session over until its player sets the game to 1x. The counter of the
// game is learned from `CGameTime::GameTimeChanged`, which is silent while the game is paused
// ([GRA] 2026-12-05 probes A2), and `WorldStartGate` needs a script update that keeps coming.
// The assist asks for one GameSetSpeed(1) when the runtime has waited for such a world for
// `after_ms` while the GUI state keeps polling (so a world that is still loading, or the main
// menu, is left alone), and again every `retry_ms` up to `max_sends` times.
class PausedStartAssist {
 public:
  explicit PausedStartAssist(mf3::sync::TimeMs after_ms = 4000, mf3::sync::TimeMs retry_ms = 10'000,
                             std::uint32_t max_sends = 3) noexcept
      : after_ms_(after_ms), retry_ms_(retry_ms), max_sends_(max_sends) {}

  void reset() noexcept;
  // `waiting`: the runtime waits on the counter or the update streak. `gui_heartbeats`: cumulative
  // GUI polls. True: send one GameSetSpeed(1) now.
  [[nodiscard]] bool observe(mf3::sync::TimeMs now, bool waiting,
                             std::uint64_t gui_heartbeats) noexcept;
  [[nodiscard]] std::uint32_t sends() const noexcept { return sends_; }

 private:
  static constexpr mf3::sync::TimeMs kGuiGapMs = 1000;
  mf3::sync::TimeMs after_ms_;
  mf3::sync::TimeMs retry_ms_;
  std::uint32_t max_sends_;
  std::optional<std::uint64_t> last_hb_;
  mf3::sync::TimeMs last_hb_change_ = 0;
  std::optional<mf3::sync::TimeMs> alive_since_;
  std::optional<mf3::sync::TimeMs> last_send_;
  std::uint32_t sends_ = 0;
};

class WorldWaitLog {
 public:
  explicit WorldWaitLog(mf3::sync::TimeMs every_ms = 5000) noexcept : every_ms_(every_ms) {}

  void reset() noexcept;
  [[nodiscard]] std::optional<std::string> observe(mf3::sync::TimeMs now,
                                                   const WorldWaitInputs& in);

 private:
  mf3::sync::TimeMs every_ms_;
  std::optional<mf3::sync::TimeMs> last_ms_;
  std::optional<WorldWaitInputs> last_;
};

// Detects world exit to main menu or world switch while guarding against long frame hitches,
// local save stalls, and active resync reloads.
class WorldLifecycleMonitor {
 public:
  explicit WorldLifecycleMonitor(WorldLifecycleConfig cfg = {}) noexcept;

  void reset() noexcept;

  [[nodiscard]] std::optional<WorldExitReason> observe(mf3::sync::TimeMs now,
                                                       const WorldSnapshot& snap,
                                                       std::uint64_t gui_heartbeats,
                                                       std::uint64_t local_saves,
                                                       bool explicit_exit, bool resyncing) noexcept;

 private:
  WorldLifecycleConfig cfg_;
  std::optional<std::int64_t> last_update_count_;
  std::optional<std::int64_t> last_tick_count_;
  std::optional<std::int64_t> last_world_entity_;
  std::optional<std::uint64_t> last_update_calls_;
  std::optional<std::uint64_t> last_world_generation_;
  std::optional<std::uint64_t> last_world_stop_count_;
  std::uint64_t last_gui_heartbeats_ = 0;
  bool seen_gui_heartbeat_ = false;
  std::uint64_t last_local_saves_ = 0;
  std::optional<mf3::sync::TimeMs> save_grace_until_;
  std::optional<mf3::sync::TimeMs> last_now_;
  mf3::sync::TimeMs silent_ms_ = 0;
  mf3::sync::TimeMs unreadable_ms_ = 0;
};

}  // namespace mf3::bridge
