#pragma once

// SyncDriver: the stitch between the game and the lockstep session. Per pump():
//   1. poll the session;
//   2. send what the command gate collected (player commands, pause / speed);
//   3. when the previous tick has finished stepping and a bundle is available:
//      execute its commands in the order given, let the game run exactly the
//      tick's number of updates, then finish the tick (sums, TICK_DONE).
// Every command, the originator's own included, executes only from a bundle.
// The game is frozen by mf3 between ticks (IGameControl).
//
// Single threaded: pump() runs on one thread (the game thread that is allowed to
// execute commands). The only cross-thread input is CommandGate.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "mf3/net/session.hpp"
#include "mf3/sync/autosave.hpp"
#include "mf3/sync/command_gate.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/peer_ports.hpp"
#include "mf3/sync/ports.hpp"
#include "mf3/sync/tick_pacing.hpp"

namespace mf3::sync {

struct SyncConfig {
  TickMapConfig tick_map;
  // Upper bound of ticks started in one pump (a client catching up must not starve the game).
  std::uint32_t max_ticks_per_pump = 16;
  // Drops identical repeated speed requests (with local_token == 0) inside this window (0 = off).
  TimeMs speed_dedupe_ms = 0;
  // Repeats of a suppressed command already reported (same GateDrop kind) are summed and reported
  // as one CommandDropped with `repeats` at most once in this window (D-154; 0 = every pump).
  TimeMs drop_repeat_every_ms = 10'000;
  // Emit a CommandExecuted event for every command of a bundle (v1 acceptance measurement,
  // D-159). Off: no event, nothing else changes.
  bool report_executed = false;
};

enum class SyncState : std::uint8_t {
  Lobby,  // before begin(): commands are refused, no ticks
  Running,
  Resyncing,  // resync in progress; poll() keeps running, no ticks until observe(*ResyncCompleted)
  Halted,
};

// A command (or speed change) that will not take effect: UI feedback.
struct CommandRejected {
  std::uint64_t local_token = 0;
  bool by_host = false;
  mf3::core::CmdRejectReason host_reason = mf3::core::CmdRejectReason::None;  // by_host
  mf3::core::Errc local_error = mf3::core::Errc::BadValue;                    // !by_host

  friend bool operator==(const CommandRejected&, const CommandRejected&) = default;
};

// The gate suppressed a player command that could not be sent.
struct CommandDropped {
  GateDrop drop;
  // 0: the first drop of its kind (drop.repeats == 1). Otherwise a summary: drop.repeats more
  // drops of the same kind in the last repeat_ms milliseconds (D-154).
  TimeMs repeat_ms = 0;
};

// The executor failed on a command of a bundle. Not fatal by itself: the failure is
// part of the exec digest, so a failure on one peer only shows up as a desync.
struct ExecFailed {
  mf3::core::Tick tick = 0;
  mf3::core::ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  mf3::core::Errc error = mf3::core::Errc::BadValue;

  friend bool operator==(const ExecFailed&, const ExecFailed&) = default;
};

struct Halted {
  HaltReason reason = HaltReason::Desync;
  mf3::core::Tick tick = 0;  // last completed tick
  std::uint16_t lane = 0;    // first diverging lane, 0 if unknown
};

struct ResyncStarted {
  friend bool operator==(const ResyncStarted&, const ResyncStarted&) = default;
};

struct ResyncCompleted {
  mf3::core::WorldNonce new_world_session_nonce = 0;
  mf3::core::Tick new_start_tick = 0;

  friend bool operator==(const ResyncCompleted&, const ResyncCompleted&) = default;
};

// A command of a bundle ran through the executor (only with SyncConfig::report_executed).
// (client_id, client_seq, tick) names the same command on every peer, so the logs of two peers
// can be paired. `wait_ms` is set on the peer that sent the command only: the wall-clock time
// from the submission to the port until this execution (the pump's clock, so its resolution is
// one pump). On the other peers it is empty.
struct CommandExecuted {
  mf3::core::Tick tick = 0;
  mf3::core::ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  mf3::core::CmdKind kind = mf3::core::CmdKind::ApiCmd;
  bool local = false;
  bool ok = false;
  std::optional<TimeMs> wait_ms;

  friend bool operator==(const CommandExecuted&, const CommandExecuted&) = default;
};

using SyncEvent = std::variant<CommandRejected, CommandDropped, ExecFailed, Halted, ResyncStarted,
                               ResyncCompleted, AutosaveEvent, CommandExecuted>;

class SyncDriver {
 public:
  // `recorder` may be null. All references must outlive the driver.
  SyncDriver(std::unique_ptr<IPeerPort> port, CommandGate& gate, ICommandExecutor& executor,
             IGameControl& game, IStateSampler& sampler, FlightRecorder* recorder = nullptr,
             SyncConfig config = {});

  // Turns on the synchronised autosave (docs/AUTOSAVE_DESIGN.md P1). Not owned; before begin().
  // Without it a SaveNow in a bundle is validated and ignored, and an OutboundSave is rejected.
  void set_autosave(AutosaveController* autosave) noexcept { autosave_ = autosave; }

  // Lobby -> Running: the gate starts intercepting, the game is frozen, a host
  // starts emitting ticks. Call once the shared save is loaded.
  void begin();

  void pump(TimeMs now);

  // Net events that the owner of the session object took with take_events():
  // acks (rejections reach the UI), desync notices (the lane for the dump), and
  // resync completion (resumes Running only after the caller applied new_world_session_nonce).
  // Loop order: pump(), session take_events() -> apply nonce on ResyncCompleted -> observe(),
  // then take_events() here; the Halted event is built by that last call so that it can name
  // the lane.
  void observe(const mf3::net::ClientEvent& event);
  void observe(const mf3::net::HostEvent& event);

  [[nodiscard]] std::vector<SyncEvent> take_events();
  [[nodiscard]] SyncState state() const noexcept { return state_; }
  [[nodiscard]] std::optional<mf3::core::Tick> last_completed_tick() const noexcept {
    return last_completed_;
  }
  [[nodiscard]] std::uint64_t exec_digest() const noexcept { return exec_digest_; }

 private:
  struct PendingLocal {
    std::uint64_t seq = 0;  // 0: unknown (host)
    std::uint64_t token = 0;
    bool is_speed = false;
    TimeMs sent_ms = 0;  // pump clock at the submission to the port
  };

  struct RepeatedDrop {
    GateDrop drop;
    TimeMs last_report = 0;
    std::uint64_t pending = 0;  // repeats seen since last_report
  };
  static constexpr std::size_t kMaxRepeatedDrops = 32;

  void report_drops(TimeMs now);
  void send_outbound(TimeMs now);
  void send_one(Outbound& item, TimeMs now);
  void send_save(const OutboundSave& save, TimeMs now);
  // Host: queues a SaveNow order; false when the port refused it.
  [[nodiscard]] bool submit_save_order(const mf3::core::SaveNowPayload& payload, TimeMs now,
                                       std::uint64_t game_token);
  void service_autosave(TimeMs now);
  [[nodiscard]] mf3::core::Result<void> handle_save_now(const mf3::core::BundleCmd& cmd,
                                                        const ExecContext& ctx);
  void run_steps(std::uint64_t steps);
  void cancel_autosave();
  void track(std::uint64_t seq, std::uint64_t token, bool is_speed, TimeMs now);
  void reject_local(std::uint64_t token, mf3::core::Errc error);
  void reject_all_pending(mf3::core::Errc error);
  void start_tick(const mf3::core::TickBundle& bundle);
  void finish_tick();
  void execute_bundle(const mf3::core::TickBundle& bundle);
  void enter_resync();
  void finish_resync_epoch(mf3::core::WorldNonce new_nonce, mf3::core::Tick new_start_tick);
  void halt(HaltReason reason);
  [[nodiscard]] bool check_halted();
  [[nodiscard]] bool check_resyncing();

  std::unique_ptr<IPeerPort> port_;
  CommandGate& gate_;
  ICommandExecutor& executor_;
  IGameControl& game_;
  IStateSampler& sampler_;
  FlightRecorder* recorder_;
  SyncConfig cfg_;

  AutosaveController* autosave_ = nullptr;
  bool saving_hold_ = false;  // tick current_tick_ waits for the autosave before it steps
  std::uint64_t held_steps_ = 0;

  SyncState state_ = SyncState::Lobby;
  bool stepping_ = false;
  TimeMs now_ = 0;  // clock of the current pump
  mf3::core::Tick current_tick_ = 0;
  std::optional<mf3::core::Tick> last_completed_;
  std::optional<std::pair<bool, std::uint8_t>> shown_state_;
  std::optional<std::pair<SimTarget, TimeMs>> last_speed_req_;
  std::uint64_t exec_digest_ = 14695981039346656037ULL;
  std::optional<DesyncNote> notice_;
  std::optional<Halted> halt_;
  bool halt_reported_ = false;
  std::vector<PendingLocal> pending_;
  std::vector<SyncEvent> events_;
  std::vector<RepeatedDrop> drop_repeats_;
};

}  // namespace mf3::sync
