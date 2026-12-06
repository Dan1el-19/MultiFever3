#include "mf3/sync/autosave.hpp"

#include <algorithm>
#include <utility>

namespace mf3::sync {

using mf3::core::Errc;

void AutosaveController::emit(AutosaveOutcome outcome, SkipReason reason, TimeMs elapsed) {
  events_.push_back(AutosaveEvent{.outcome = outcome,
                                  .reason = reason,
                                  .slot = job_.what.slot,
                                  .save_seq = job_.what.save_seq,
                                  .tick = job_.tick,
                                  .elapsed_ms = elapsed});
}

SaveDecision AutosaveController::plan_order(TimeMs now, bool is_auto) {
  SaveDecision decision;
  const auto skip = [&](SkipReason reason) {
    decision.reason = reason;
    events_.push_back(AutosaveEvent{.outcome = AutosaveOutcome::Skipped, .reason = reason});
    return decision;
  };
  if (awaiting_ || phase_ != Phase::Idle) {
    return skip(SkipReason::Busy);
  }
  if (last_order_ && now >= *last_order_ && now - *last_order_ < cfg_.min_gap_ms) {
    return skip(SkipReason::TooSoon);
  }
  if (activity_ == 0) {
    return skip(SkipReason::NoChanges);
  }
  decision.submit = true;
  decision.payload =
      mf3::core::SaveNowPayload{.slot = next_slot_, .is_auto = is_auto, .save_seq = next_seq_};
  return decision;
}

void AutosaveController::order_submitted(TimeMs now, const mf3::core::SaveNowPayload& payload) {
  awaiting_ = true;
  last_order_ = now;
  next_slot_ = payload.slot == 1 ? std::uint8_t{2} : std::uint8_t{1};
  next_seq_ = payload.save_seq + 1;
}

void AutosaveController::order_failed() {
  awaiting_ = false;
  events_.push_back(
      AutosaveEvent{.outcome = AutosaveOutcome::Skipped, .reason = SkipReason::SubmitFailed});
}

void AutosaveController::note_request(TimeMs now) {
  ++requests_;
  last_request_ = now;
}

void AutosaveController::note_client_request() {
  events_.push_back(
      AutosaveEvent{.outcome = AutosaveOutcome::Skipped, .reason = SkipReason::ClientRequest});
}

void AutosaveController::note_bundle(const mf3::core::TickBundle& bundle) {
  bundle_runs_ = !bundle.paused;
  const auto commands = static_cast<std::uint64_t>(std::ranges::count_if(
      bundle.cmds,
      [](const mf3::core::BundleCmd& c) { return c.cmd_kind != mf3::core::CmdKind::SaveNow; }));
  activity_ += commands + (bundle_runs_ ? 1U : 0U);
}

mf3::core::Result<void> AutosaveController::on_save_now(mf3::core::Tick tick,
                                                        const mf3::core::BundleCmd& cmd, bool local,
                                                        std::uint64_t local_token) {
  const auto payload = mf3::core::parse_save_now(cmd.cmd_data);
  if (!payload) {
    if (local_token != 0) {
      writer_.abandon(local_token);
    }
    return mf3::core::fail(payload.error());
  }
  if (cmd.client_id != mf3::core::kHostClientId) {
    if (local_token != 0) {
      writer_.abandon(local_token);
    }
    return mf3::core::fail(Errc::BadValue);  // only the host orders saves
  }
  if (local) {
    awaiting_ = false;
  }
  if (phase_ != Phase::Idle) {
    // Two orders in one bundle: the second one is dropped on every peer alike.
    if (local_token != 0) {
      writer_.abandon(local_token);
    }
    job_.what = *payload;  // for the event only
    events_.push_back(AutosaveEvent{.outcome = AutosaveOutcome::Skipped,
                                    .reason = SkipReason::Busy,
                                    .slot = payload->slot,
                                    .save_seq = payload->save_seq,
                                    .tick = tick});
    return {};
  }
  // What follows the save in this tick is the only activity left to count.
  activity_ = bundle_runs_ ? 1U : 0U;
  job_ = AutosaveJob{.what = *payload, .tick = tick, .local = local, .local_token = local_token};
  phase_ = Phase::Draining;
  phase_since_.reset();
  return {};
}

void AutosaveController::finish_phase() {
  phase_ = Phase::Idle;
  phase_since_.reset();
  job_.local_token = 0;
}

void AutosaveController::poll(TimeMs now) {
  if (phase_ == Phase::Draining) {
    if (!phase_since_) {
      phase_since_ = now;
    }
    if (!writer_.replay_idle()) {
      if (now < *phase_since_ || now - *phase_since_ < cfg_.drain_timeout_ms) {
        return;
      }
      if (job_.local_token != 0) {
        writer_.abandon(job_.local_token);
      }
      emit(AutosaveOutcome::Skipped, SkipReason::DrainTimeout);
      finish_phase();
      return;
    }
    const auto started = writer_.begin(job_);  // consumes local_token either way
    job_.local_token = 0;
    if (!started) {
      emit(AutosaveOutcome::Failed, SkipReason::BeginFailed);
      finish_phase();
      return;
    }
    ++saves_started_;
    phase_ = Phase::Running;
    phase_since_ = now;
  }
  if (phase_ != Phase::Running) {
    return;
  }
  const TimeMs elapsed = now >= *phase_since_ ? now - *phase_since_ : 0;
  switch (writer_.poll()) {
    case SaveProgress::Done:
      emit(AutosaveOutcome::Saved, SkipReason::None, elapsed);
      finish_phase();
      return;
    case SaveProgress::Failed:
      emit(AutosaveOutcome::Failed, SkipReason::None, elapsed);
      finish_phase();
      return;
    case SaveProgress::Running:
      break;
  }
  if (elapsed >= cfg_.save_timeout_ms) {
    writer_.cancel();
    emit(AutosaveOutcome::TimedOut, SkipReason::None, elapsed);
    finish_phase();
  }
}

void AutosaveController::cancel() {
  awaiting_ = false;
  if (phase_ == Phase::Running) {
    writer_.cancel();
  } else if (phase_ == Phase::Draining && job_.local_token != 0) {
    writer_.abandon(job_.local_token);
  }
  if (phase_ != Phase::Idle) {
    emit(AutosaveOutcome::Skipped, SkipReason::Cancelled);
  }
  finish_phase();
}

std::vector<AutosaveEvent> AutosaveController::take_events() { return std::exchange(events_, {}); }

}  // namespace mf3::sync
