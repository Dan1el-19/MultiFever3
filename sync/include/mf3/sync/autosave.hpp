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
// Single threaded (the thread that pumps SyncDriver). Portable; the game side is
// IAutosaveWriter (game_bridge/).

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
};

// What a peer has to save. `local_token` is the deferred game command of this peer's own
// autosave request (host only, else 0); the writer takes ownership of it with begin() or
// abandon() and never both.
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
  // Starts writing the file for `job.what.slot`. Consumes job.local_token, also on error.
  [[nodiscard]] virtual mf3::core::Result<void> begin(const AutosaveJob& job) = 0;
  [[nodiscard]] virtual SaveProgress poll() = 0;
  // Gives up the running save (resync, halt, timeout).
  virtual void cancel() noexcept = 0;
  // The save was skipped: finish the game's own request without a file.
  virtual void abandon(std::uint64_t local_token) noexcept = 0;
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
  void order_submitted(TimeMs now, const mf3::core::SaveNowPayload& payload);
  void order_failed();
  // Client: the game asked, the host decides. Reports Skipped(ClientRequest).
  void note_client_request();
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

 private:
  enum class Phase : std::uint8_t { Idle, Draining, Running };

  void emit(AutosaveOutcome outcome, SkipReason reason, TimeMs elapsed = 0);
  void finish_phase();

  IAutosaveWriter& writer_;
  AutosaveConfig cfg_;

  // planning (host)
  std::optional<TimeMs> last_order_;
  bool awaiting_ = false;  // order submitted, its SaveNow not executed yet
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
  std::vector<AutosaveEvent> events_;
};

}  // namespace mf3::sync
