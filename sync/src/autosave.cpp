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

void AutosaveController::order_submitted(TimeMs now, const mf3::core::SaveNowPayload& payload,
                                         std::uint64_t game_token) {
  now_ = now;
  awaiting_ = true;
  awaiting_since_ = now;
  if (cfg_.release_game_command_early && game_token != 0) {
    // Runs before our save (D-155); phase_ is Idle here (plan_order refused otherwise).
    writer_.release_game_save(game_token);
    ++game_released_;
    game_token = 0;
  }
  order_token_ = game_token;
  last_order_ = now;
  next_slot_ = payload.slot == 1 ? std::uint8_t{2} : std::uint8_t{1};
  next_seq_ = payload.save_seq + 1;
}

void AutosaveController::order_failed() {
  awaiting_ = false;
  order_token_ = 0;
  events_.push_back(
      AutosaveEvent{.outcome = AutosaveOutcome::Skipped, .reason = SkipReason::SubmitFailed});
}

void AutosaveController::note_request(TimeMs now) {
  now_ = now;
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
  // The game's command behind this order: handed in by the caller or kept since order_submitted().
  std::uint64_t game_token = 0;
  if (local) {
    game_token = local_token != 0 ? local_token : order_token_;
    order_token_ = 0;
    awaiting_ = false;
  }
  const auto payload = mf3::core::parse_save_now(cmd.cmd_data);
  if (!payload) {
    game_save_unused(now_, game_token, false);
    return mf3::core::fail(payload.error());
  }
  if (cmd.client_id != mf3::core::kHostClientId) {
    game_save_unused(now_, game_token, false);
    return mf3::core::fail(Errc::BadValue);  // only the host orders saves
  }
  if (phase_ != Phase::Idle) {
    // Two orders in one bundle: the second one is dropped on every peer alike. Its game command
    // waits for the running save to end.
    game_save_unused(now_, game_token, false);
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
  job_ = AutosaveJob{.what = *payload, .tick = tick, .local = local, .local_token = game_token};
  phase_ = Phase::Draining;
  phase_since_.reset();
  return {};
}

void AutosaveController::release_game_save(std::uint64_t token) {
  if (token == 0) {
    return;
  }
  if (cfg_.release_game_command) {
    writer_.release_game_save(token);
    ++game_released_;
  } else {
    writer_.drop_game_save(token);
    ++game_dropped_;
  }
}

void AutosaveController::release_held() {
  auto held = std::exchange(held_, {});
  for (const HeldGameSave& h : held) {
    release_game_save(h.token);
  }
}

void AutosaveController::game_save_unused(TimeMs now, std::uint64_t local_token,
                                          bool wait_for_order) {
  if (local_token == 0) {
    return;
  }
  now_ = std::max(now_, now);
  if (cfg_.release_game_command_early && phase_ == Phase::Idle) {
    writer_.release_game_save(local_token);  // D-155: before our save, never after it
    ++game_released_;
    return;
  }
  if (!cfg_.release_game_command) {
    release_game_save(local_token);  // dropped: nothing to wait for
    return;
  }
  if (phase_ != Phase::Idle || awaiting_ || wait_for_order) {
    held_.push_back(HeldGameSave{.token = local_token, .since = now_});
    return;
  }
  release_game_save(local_token);
}

void AutosaveController::service(TimeMs now) {
  now_ = now;
  if (awaiting_ && now >= awaiting_since_ && now - awaiting_since_ >= cfg_.order_timeout_ms) {
    // The order never came back as a SaveNow (rejected, lost): stop waiting for it.
    awaiting_ = false;
    if (order_token_ != 0) {
      held_.push_back(HeldGameSave{.token = std::exchange(order_token_, 0), .since = now});
    }
  }
  if (phase_ != Phase::Idle || awaiting_ || held_.empty()) {
    return;
  }
  std::erase_if(held_, [&](const HeldGameSave& h) {
    if (now >= h.since && now - h.since < cfg_.hold_for_order_ms) {
      return false;
    }
    release_game_save(h.token);
    return true;
  });
}

std::optional<SaveDecision> AutosaveController::due_timer_order(TimeMs now) {
  now_ = now;
  if (cfg_.own_timer_ms == 0 || requests_ == 0 || awaiting_ || phase_ != Phase::Idle) {
    return std::nullopt;
  }
  TimeMs reference = 0;
  for (const auto& t : {last_request_, last_order_, last_timer_}) {
    if (t) {
      reference = std::max(reference, *t);
    }
  }
  if (now < reference || now - reference < cfg_.own_timer_ms) {
    return std::nullopt;
  }
  last_timer_ = now;
  SaveDecision decision = plan_order(now, true);
  if (!decision.submit) {
    return std::nullopt;  // plan_order reported why
  }
  ++timer_orders_;
  return decision;
}

void AutosaveController::finish_phase() {
  phase_ = Phase::Idle;
  phase_since_.reset();
  game_waited_ = false;
  release_game_save(std::exchange(job_.local_token, 0));
  release_held();
}

void AutosaveController::poll(TimeMs now) {
  now_ = now;
  if (phase_ == Phase::Draining) {
    if (!phase_since_) {
      phase_since_ = now;
    }
    if (!writer_.replay_idle()) {
      if (now < *phase_since_ || now - *phase_since_ < cfg_.drain_timeout_ms) {
        return;
      }
      emit(AutosaveOutcome::Skipped, SkipReason::DrainTimeout);
      finish_phase();  // the game's own save runs instead
      return;
    }
    if (cfg_.release_game_command_early && writer_.game_save_busy()) {
      if (now < *phase_since_ || now - *phase_since_ < cfg_.game_save_wait_ms) {
        game_waited_ = true;
        return;  // the game's own save is still running: ours must not overlap it
      }
      // Waited long enough: go on (the writer's check may be wrong), the log shows it.
      emit(AutosaveOutcome::Skipped, SkipReason::GameSaveWait);
    }
    if (game_waited_) {
      ++game_waits_;
      game_waited_ = false;
    }
    const auto started = writer_.begin(job_);
    if (!started) {
      emit(AutosaveOutcome::Failed, SkipReason::BeginFailed);
      finish_phase();  // the game's own save runs instead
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
  // Resync, halt or end of the session: nothing is released here. A native save must not start
  // while the world is being saved and reloaded; the held commands go out through service() once
  // the session runs again (or with the deferred store when the session stops).
  awaiting_ = false;
  if (order_token_ != 0) {
    held_.push_back(HeldGameSave{.token = std::exchange(order_token_, 0), .since = now_});
  }
  if (phase_ == Phase::Running) {
    writer_.cancel();
  }
  if (phase_ != Phase::Idle) {
    emit(AutosaveOutcome::Skipped, SkipReason::Cancelled);
    if (job_.local_token != 0) {
      held_.push_back(HeldGameSave{.token = std::exchange(job_.local_token, 0), .since = now_});
    }
  }
  phase_ = Phase::Idle;
  phase_since_.reset();
}

std::vector<AutosaveEvent> AutosaveController::take_events() { return std::exchange(events_, {}); }

}  // namespace mf3::sync
