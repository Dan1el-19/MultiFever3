#pragma once

// Synchronised autosave (docs/AUTOSAVE_DESIGN.md P1, D-84).
//
// Idea: every peer saves the SAME world at the SAME lockstep tick, in parallel, each to its
// own file. The host decides (it owns the game's autosave timer that triggers the request);
// the order travels as an ordinary lockstep command, CmdKind::SaveNow (core/cmd/save_now.hpp),
// so it reaches every peer at one tick in one position of the bundle. No new message type is
// needed: the existing tick barrier holds the host while a slower peer is still saving.
//
//   game autosave (host)  -> gate (type 13, isAutosave) -> OutboundSave -> plan_order()
//                          -> submit SaveNow -> TICK_BUNDLE(T) -> on_save_now() on every peer
//   SyncDriver holds tick T after its commands ran (no steps, no TICK_DONE) until poll()
//   says the save is over: wait for the replay queue to drain, writer.begin(), writer.poll().
//
// A save that fails, times out or is skipped is NOT a desync: the result of on_save_now()
// depends only on the bundle (it feeds the exec digest), never on the local writer.
//
// The game's own GameSave command (the one that triggered the request) is DROPPED by default
// (D-84): the game then stops ordering autosaves ([GRA] 2026-12-06) and the host's own timer
// (`own_timer_ms`) orders the synchronised saves instead (D-104). Releasing the command instead
// (`release_game_command`, D-103) makes the game assert `IsCurrentlySaving()` in its completion
// lambda and crash ([GRA] 2026-12-07), so it stays an experiment. In release mode the controller
// holds the command and releases it when the synchronised save is over, whatever its outcome (a
// client's command waits for the host's order, up to `hold_for_order_ms`).
//
// Single threaded (the thread that pumps SyncDriver). Portable; the game side is
// IAutosaveWriter (game_bridge/).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "mf3/core/cmd/save_now.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"
#include "mf3/sync/tick_pacing.hpp"

namespace mf3::sync {

struct AutosaveConfig {
  // Orders closer than this to the previous one are skipped (the design's 0.5 x the game's
  // interval; the interval itself is not read from the game's settings, GOG != Steam).
  TimeMs min_gap_ms = 300'000;
  // Waiting for the command replay queue to drain before saving ("wait for builds in
  // progress", MPFever waits up to 10 s); on expiry the save is skipped.
  TimeMs drain_timeout_ms = 10'000;
  // A save that has not finished by then is given up (warning, session goes on, no file).
  TimeMs save_timeout_ms = 180'000;
  // A game command held back while no save can run (client waiting for the host's order, a save
  // already in flight, a resync) is released after this long once saving is possible again.
  TimeMs hold_for_order_ms = 20'000;
  // An order that was submitted but never executed (rejected, lost) stops blocking new orders.
  TimeMs order_timeout_ms = 30'000;
  // Host: when the game has requested autosaves before but has been silent (and no order was
  // placed) for this long, the host orders a save from its own timer. 0 = off.
  TimeMs own_timer_ms = 0;
  // Experimental (D-103, crashed the host in the game): run the game's own command after the
  // synchronised save instead of dropping it. Last member: aggregate initialisers name the others.
  bool release_game_command = false;
  // D-155 (experimental): the game's own GameSave command runs at once, before our save, instead
  // of being dropped. Its completion then finds the game's saving state set (the assertion of
  // D-103 came from running it after our save had cleared the state), the dialog "Autosave..."
  // ends and the game orders again. Our save starts only after the writer reports the game's
  // own save finished (`IAutosaveWriter::game_save_busy`), at most `game_save_wait_ms` later.
  // A command that arrives while our save runs is dropped (running it then would repeat D-103).
  bool release_game_command_early = false;
  TimeMs game_save_wait_ms = 60'000;
};

// What a peer has to save. `local_token` is the deferred game command of this peer's own
// autosave request (host only, else 0). The controller keeps it and hands it back with
// IAutosaveWriter::release_game_save() once the save is over; begin() does not touch it.
struct AutosaveJob {
  mf3::core::SaveNowPayload what;
  mf3::core::Tick tick = 0;
  bool local = false;
  std::uint64_t local_token = 0;
};

enum class SaveProgress : std::uint8_t { Running, Done, Failed };

// The game side. All calls on the pumping (game UI) thread, never blocking.
class IAutosaveWriter {
 public:
  IAutosaveWriter() = default;
  IAutosaveWriter(const IAutosaveWriter&) = delete;
  IAutosaveWriter& operator=(const IAutosaveWriter&) = delete;
  IAutosaveWriter(IAutosaveWriter&&) = delete;
  IAutosaveWriter& operator=(IAutosaveWriter&&) = delete;
  virtual ~IAutosaveWriter() = default;

  // No command replayed from a bundle is still in flight (the world is settled).
  [[nodiscard]] virtual bool replay_idle() const = 0;
  // Starts writing the file for `job.what.slot`. Does not touch job.local_token.
  [[nodiscard]] virtual mf3::core::Result<void> begin(const AutosaveJob& job) = 0;
  [[nodiscard]] virtual SaveProgress poll() = 0;
  // Gives up the running save (resync, halt, timeout).
  virtual void cancel() noexcept = 0;
  // Lets the game's own held GameSave command run (D-103, experimental). Never called while a
  // save of this writer is running.
  virtual void release_game_save(std::uint64_t local_token) noexcept = 0;
  // Forgets the game's own held GameSave command without running it (the default, D-84).
  virtual void drop_game_save(std::uint64_t local_token) noexcept = 0;
  // D-155: the game's own save, started by release_game_save(), has not finished yet. Polled
  // before our save starts.
  [[nodiscard]] virtual bool game_save_busy() { return false; }
};

enum class AutosaveOutcome : std::uint8_t { Skipped, Saved, Failed, TimedOut };

enum class SkipReason : std::uint8_t {
  None,
  TooSoon,        // host: previous order is younger than min_gap_ms
  NoChanges,      // host: nothing ran since the previous save
  Busy,           // an order is in flight or a save is running
  ClientRequest,  // a client's own autosave: the host decides, this game saves from the order
  SubmitFailed,   // host: the order could not be queued
  DrainTimeout,   // replay queue did not drain in drain_timeout_ms
  Cancelled,      // resync or halt
  BeginFailed,    // writer refused to start (reported as Failed)
  GameSaveWait,   // D-155: the game's own save did not end in time, ours started anyway
};

struct AutosaveEvent {
  AutosaveOutcome outcome = AutosaveOutcome::Skipped;
  SkipReason reason = SkipReason::None;
  std::uint8_t slot = 0;
  std::uint32_t save_seq = 0;
  mf3::core::Tick tick = 0;
  TimeMs elapsed_ms = 0;  // Saved / Failed / TimedOut: from begin() to the end

  friend bool operator==(const AutosaveEvent&, const AutosaveEvent&) = default;
};

[[nodiscard]] constexpr const char* skip_reason_name(SkipReason r) noexcept {
  switch (r) {
    case SkipReason::None:
      return "none";
    case SkipReason::TooSoon:
      return "too_soon";
    case SkipReason::NoChanges:
      return "no_changes";
    case SkipReason::Busy:
      return "busy";
    case SkipReason::ClientRequest:
      return "client_request";
    case SkipReason::SubmitFailed:
      return "submit_failed";
    case SkipReason::DrainTimeout:
      return "drain_timeout";
    case SkipReason::Cancelled:
      return "cancelled";
    case SkipReason::BeginFailed:
      return "begin_failed";
    case SkipReason::GameSaveWait:
      return "game_save_wait";
  }
  return "unknown";
}

// Host's answer to the game's autosave request.
struct SaveDecision {
  bool submit = false;
  mf3::core::SaveNowPayload payload;
  SkipReason reason = SkipReason::None;  // when !submit
};

class AutosaveController {
 public:
  AutosaveController(IAutosaveWriter& writer, AutosaveConfig config = {})
      : writer_(writer), cfg_(config) {}

  // ---- host: the game asked for an autosave --------------------------------------------
  // Decides whether to order one. Emits a Skipped event when not. Does not change the
  // planning state: call order_submitted() once the order is queued.
  [[nodiscard]] SaveDecision plan_order(TimeMs now, bool is_auto);
  // `game_token`: the game's own command that triggered the order (0 = none, e.g. the own timer);
  // the controller keeps it until the synchronised save is over.
  void order_submitted(TimeMs now, const mf3::core::SaveNowPayload& payload,
                       std::uint64_t game_token = 0);
  void order_failed();
  // Host: the game has been silent for `own_timer_ms`; returns the order to submit (the caller
  // then calls order_submitted(now, payload, 0)), or nothing. Skips are reported as events and
  // rate limited to one attempt per `own_timer_ms`.
  [[nodiscard]] std::optional<SaveDecision> due_timer_order(TimeMs now);
  // Housekeeping once per pump while the session runs: expires a lost order and releases game
  // commands that waited long enough.
  void service(TimeMs now);
  // Client: the game asked, the host decides. Reports Skipped(ClientRequest).
  void note_client_request();
  // The game's own command `local_token` is not needed for a synchronised save (the order was
  // skipped or failed, or this is a client). Dropped at once by default; with
  // `release_game_command` released as soon as saving is possible.
  // `wait_for_order`: keep it until the next save is over (a client waits for the host's order).
  void game_save_unused(TimeMs now, std::uint64_t local_token, bool wait_for_order);
  // Every autosave request of this peer's game (host and client), before it is decided on.
  // Counts only; the log shows whether the game keeps ordering after its command was dropped
  // (D-93): `requests()` / `last_request()`.
  void note_request(TimeMs now);

  // ---- every peer ------------------------------------------------------------------------
  // Called once per bundle, before its commands run: feeds the "anything changed" rule.
  void note_bundle(const mf3::core::TickBundle& bundle);
  // A SaveNow of tick `tick`. The result depends on the bundle alone (digest-safe).
  [[nodiscard]] mf3::core::Result<void> on_save_now(mf3::core::Tick tick,
                                                    const mf3::core::BundleCmd& cmd, bool local,
                                                    std::uint64_t local_token);
  // True from on_save_now() until the save is over: the driver must not step the tick.
  [[nodiscard]] bool holds_tick() const noexcept { return phase_ != Phase::Idle; }
  void poll(TimeMs now);
  // Resync, halt or end of session: drops what is pending, cancels a running save.
  void cancel();

  [[nodiscard]] std::vector<AutosaveEvent> take_events();

  // Introspection (tests, logs).
  [[nodiscard]] bool order_in_flight() const noexcept { return awaiting_; }
  [[nodiscard]] std::uint64_t activity() const noexcept { return activity_; }
  [[nodiscard]] std::uint64_t saves_started() const noexcept { return saves_started_; }
  [[nodiscard]] std::uint64_t requests() const noexcept { return requests_; }
  [[nodiscard]] std::optional<TimeMs> last_request() const noexcept { return last_request_; }
  [[nodiscard]] std::uint64_t timer_orders() const noexcept { return timer_orders_; }
  [[nodiscard]] std::uint64_t game_saves_released() const noexcept { return game_released_; }
  [[nodiscard]] std::uint64_t game_saves_dropped() const noexcept { return game_dropped_; }
  [[nodiscard]] std::uint64_t game_save_waits() const noexcept { return game_waits_; }
  [[nodiscard]] std::size_t game_saves_held() const noexcept { return held_.size(); }

 private:
  enum class Phase : std::uint8_t { Idle, Draining, Running };

  struct HeldGameSave {
    std::uint64_t token = 0;
    TimeMs since = 0;
  };

  void emit(AutosaveOutcome outcome, SkipReason reason, TimeMs elapsed = 0);
  void finish_phase();
  void release_game_save(std::uint64_t token);
  void release_held();

  IAutosaveWriter& writer_;
  AutosaveConfig cfg_;

  // planning (host)
  std::optional<TimeMs> last_order_;
  std::optional<TimeMs> last_timer_;
  bool awaiting_ = false;  // order submitted, its SaveNow not executed yet
  TimeMs awaiting_since_ = 0;
  std::uint64_t order_token_ = 0;  // the game's command behind the pending order
  std::uint8_t next_slot_ = 1;
  std::uint32_t next_seq_ = 1;

  // every peer
  std::uint64_t activity_ = 0;  // work done since the last SaveNow was executed
  bool bundle_runs_ = false;    // the current bundle steps the game
  Phase phase_ = Phase::Idle;
  AutosaveJob job_;
  std::optional<TimeMs> phase_since_;
  std::uint64_t saves_started_ = 0;
  std::uint64_t requests_ = 0;
  std::optional<TimeMs> last_request_;
  std::uint64_t timer_orders_ = 0;
  std::uint64_t game_released_ = 0;
  std::uint64_t game_dropped_ = 0;
  bool game_waited_ = false;
  std::uint64_t game_waits_ = 0;  // saves that waited for the game's own save (D-155)
  TimeMs now_ = 0;                // last time seen, for held commands noted without a clock
  std::vector<HeldGameSave> held_;
  std::vector<AutosaveEvent> events_;
};

}  // namespace mf3::sync
