#include "mf3/sync/sync_driver.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

namespace mf3::sync {

using mf3::core::Errc;

namespace {

void fold(std::uint64_t& h, std::uint64_t v) noexcept {
  std::array<std::uint8_t, 8> b{};
  for (std::size_t i = 0; i < b.size(); ++i) {
    b[i] = static_cast<std::uint8_t>(v >> (8U * i));
  }
  h = fnv1a64(b, h);
}

}  // namespace

SyncDriver::SyncDriver(std::unique_ptr<IPeerPort> port, CommandGate& gate,
                       ICommandExecutor& executor, IGameControl& game, IStateSampler& sampler,
                       FlightRecorder* recorder, SyncConfig config)
    : port_(std::move(port)),
      gate_(gate),
      executor_(executor),
      game_(game),
      sampler_(sampler),
      recorder_(recorder),
      cfg_(config) {}

void SyncDriver::begin() {
  if (state_ != SyncState::Lobby) {
    return;
  }
  gate_.set_mode(GateMode::Intercept);
  game_.freeze();
  port_->begin();
  state_ = SyncState::Running;
}

void SyncDriver::observe(const mf3::net::ClientEvent& event) {
  if (const auto* ack = std::get_if<mf3::net::ClientCommandAcked>(&event)) {
    const auto it = std::ranges::find_if(
        pending_, [&](const PendingLocal& p) { return p.seq != 0 && p.seq == ack->client_seq; });
    if (it == pending_.end()) {
      return;
    }
    if (!ack->accepted) {
      events_.emplace_back(CommandRejected{
          .local_token = it->token, .by_host = true, .host_reason = ack->reject_reason});
      pending_.erase(it);
    } else if (it->is_speed) {
      pending_.erase(it);  // a speed change is never executed from a bundle
    }
  } else if (const auto* notice = std::get_if<mf3::net::ClientDesyncNoticed>(&event)) {
    notice_ = DesyncNote{.tick = notice->tick, .sum_id = notice->sum_id};
    if (recorder_ != nullptr) {
      recorder_->note_desync(notice->tick, notice->sum_id);
    }
  } else if (const auto* done = std::get_if<mf3::net::ClientResyncCompleted>(&event)) {
    finish_resync_epoch(done->new_world_session_nonce, done->new_start_tick);
  }
}

void SyncDriver::observe(const mf3::net::HostEvent& event) {
  if (const auto* d = std::get_if<mf3::net::HostDesyncDetected>(&event)) {
    notice_ = DesyncNote{.tick = d->tick, .sum_id = d->sum_id};
    if (recorder_ != nullptr) {
      recorder_->note_desync(d->tick, d->sum_id);
    }
  } else if (const auto* done = std::get_if<mf3::net::HostResyncCompleted>(&event)) {
    finish_resync_epoch(done->new_world_session_nonce, done->new_start_tick);
  }
}

std::vector<SyncEvent> SyncDriver::take_events() {
  auto out = std::exchange(events_, {});
  if (autosave_ != nullptr) {
    for (const AutosaveEvent& e : autosave_->take_events()) {
      out.emplace_back(e);
    }
  }
  if (halt_ && !halt_reported_) {
    // Reported here, not in halt(): the desync notice that names the lane reaches the
    // driver through observe(), after the pump that detected the halt.
    halt_reported_ = true;
    Halted h = *halt_;
    if (h.reason == HaltReason::Desync && notice_) {
      h.lane = notice_->sum_id;
    }
    out.emplace_back(h);
  }
  return out;
}

void SyncDriver::reject_all_pending(Errc error) {
  auto stale = std::exchange(pending_, {});
  for (const PendingLocal& p : stale) {
    if (p.token != 0) {
      reject_local(p.token, error);
    }
  }
}

void SyncDriver::enter_resync() {
  if (state_ == SyncState::Resyncing || state_ == SyncState::Halted) {
    return;
  }
  state_ = SyncState::Resyncing;
  stepping_ = false;
  cancel_autosave();
  reject_all_pending(Errc::OutOfOrder);
  events_.emplace_back(ResyncStarted{});
}

void SyncDriver::finish_resync_epoch(mf3::core::WorldNonce new_nonce,
                                     mf3::core::Tick new_start_tick) {
  if (state_ == SyncState::Halted) {
    return;
  }
  stepping_ = false;
  cancel_autosave();
  current_tick_ = new_start_tick;
  last_completed_.reset();
  shown_state_.reset();
  last_speed_req_.reset();
  exec_digest_ = 14695981039346656037ULL;
  notice_.reset();
  reject_all_pending(Errc::OutOfOrder);
  port_->on_resync_completed();
  game_.freeze();
  state_ = SyncState::Running;
  events_.emplace_back(
      ResyncCompleted{.new_world_session_nonce = new_nonce, .new_start_tick = new_start_tick});
}

void SyncDriver::halt(HaltReason reason) {
  if (state_ == SyncState::Halted) {
    return;
  }
  state_ = SyncState::Halted;
  stepping_ = false;
  cancel_autosave();
  halt_ = Halted{.reason = reason, .tick = last_completed_.value_or(0), .lane = 0};
  if (const auto info = port_->desync_info()) {
    notice_ = info;
    if (recorder_ != nullptr) {
      recorder_->note_desync(info->tick, info->sum_id);
    }
  }
}

bool SyncDriver::check_halted() {
  if (const auto reason = port_->halted()) {
    halt(*reason);
  }
  return state_ == SyncState::Halted;
}

bool SyncDriver::check_resyncing() {
  if (state_ == SyncState::Running && port_->resyncing()) {
    enter_resync();
  }
  return state_ == SyncState::Resyncing;
}

void SyncDriver::report_drops(TimeMs now) {
  // The first drop of a kind is reported at once; its repeats (a GUI that sends the same command on
  // every frame) are summed and reported at most once per drop_repeat_every_ms (D-154).
  for (const GateDrop& d : gate_.take_drops()) {
    auto it = std::find_if(drop_repeats_.begin(), drop_repeats_.end(),
                           [&](const RepeatedDrop& r) { return r.drop.same_kind(d); });
    if (it == drop_repeats_.end()) {
      if (drop_repeats_.size() >= kMaxRepeatedDrops) {
        drop_repeats_.erase(drop_repeats_.begin());
      }
      GateDrop first = d;
      first.repeats = 1;
      events_.emplace_back(CommandDropped{.drop = first});
      drop_repeats_.push_back(
          RepeatedDrop{.drop = first, .last_report = now, .pending = d.repeats - 1});
    } else {
      it->pending += d.repeats;
    }
  }
  for (RepeatedDrop& r : drop_repeats_) {
    if (r.pending != 0 && now - r.last_report >= cfg_.drop_repeat_every_ms) {
      GateDrop summary = r.drop;
      summary.repeats = r.pending;
      events_.emplace_back(CommandDropped{.drop = summary, .repeat_ms = now - r.last_report});
      r.pending = 0;
      r.last_report = now;
    }
  }
}

void SyncDriver::pump(TimeMs now) {
  if (state_ == SyncState::Halted) {
    return;
  }
  now_ = now;
  port_->poll(now);
  report_drops(now);
  if (check_halted()) {
    return;
  }
  if (check_resyncing()) {
    // Keep draining player commands with local rejection so UI tools never hang, and do not
    // advance ticks until the caller applies the new world_session_nonce and calls observe().
    send_outbound(now);
    return;
  }
  send_outbound(now);
  if (state_ != SyncState::Running) {
    return;
  }
  if (autosave_ != nullptr) {
    service_autosave(now);
  }

  for (std::uint32_t i = 0; i < cfg_.max_ticks_per_pump; ++i) {
    if (saving_hold_ && autosave_ != nullptr) {
      // The tick's commands ran; the save of this peer is part of the tick. No steps and no
      // TICK_DONE until it is over, so the barrier holds the others, not the connection.
      autosave_->poll(now);
      if (autosave_->holds_tick()) {
        break;
      }
      saving_hold_ = false;
      run_steps(std::exchange(held_steps_, 0));
      if (state_ != SyncState::Running) {
        return;
      }
    }
    if (stepping_) {
      if (!game_.steps_finished()) {
        break;
      }
      finish_tick();
      if (check_halted() || check_resyncing()) {
        return;
      }
    }
    if (!port_->ready() || !port_->can_step(now)) {
      break;
    }
    auto bundle = port_->begin_step(now);
    if (!bundle) {
      halt(HaltReason::StepFailure);
      return;
    }
    start_tick(*bundle);
    if (state_ != SyncState::Running) {
      return;
    }
  }
}

void SyncDriver::send_outbound(TimeMs now) {
  auto items = gate_.drain();
  const bool accepting = state_ == SyncState::Running && port_->ready();
  for (Outbound& item : items) {
    if (accepting) {
      send_one(item, now);
      continue;
    }
    std::uint64_t token = 0;
    if (const auto* cmd = std::get_if<OutboundCommand>(&item)) {
      token = cmd->command.local_token;
    } else if (const auto* speed = std::get_if<OutboundSpeed>(&item)) {
      token = speed->local_token;
    } else {
      token = std::get<OutboundSave>(item).local_token;
    }
    if (autosave_ != nullptr && std::holds_alternative<OutboundSave>(item)) {
      // The game's own autosave must not be dropped (D-103): it waits until the session runs.
      autosave_->game_save_unused(now, token, true);
      continue;
    }
    reject_local(token, Errc::OutOfOrder);  // lobby, loading or halted
  }
}

void SyncDriver::send_one(Outbound& item, TimeMs now) {
  if (auto* cmd = std::get_if<OutboundCommand>(&item)) {
    const std::uint64_t token = cmd->command.local_token;
    auto seq = port_->submit_command(
        port_->company(), mf3::net::OpaqueCommand{.cmd_kind = cmd->command.kind,
                                                  .payload = std::move(cmd->command.data),
                                                  .bbox = cmd->command.bbox});
    if (!seq) {
      reject_local(token, seq.error());
    } else {
      track(*seq, token, false, now);
    }
    return;
  }
  if (const auto* save = std::get_if<OutboundSave>(&item)) {
    send_save(*save, now);
    return;
  }
  const auto& speed = std::get<OutboundSpeed>(item);
  if (cfg_.speed_dedupe_ms > 0 && speed.local_token == 0 && last_speed_req_.has_value() &&
      last_speed_req_->first == speed.target && now >= last_speed_req_->second &&
      now - last_speed_req_->second < cfg_.speed_dedupe_ms) {
    return;  // Coalesce repeated identical speed button presses within the dedupe window.
  }
  const auto prev_req = last_speed_req_;
  last_speed_req_ = std::pair(speed.target, now);

  // If already unpaused (and no pause request is in flight), changing speed needs only SET_SPEED.
  const bool was_paused_or_unknown = !shown_state_.has_value() || shown_state_->first ||
                                     (prev_req.has_value() && prev_req->first.paused);
  if (!speed.target.paused && !was_paused_or_unknown) {
    auto only_speed = port_->submit_speed(speed.target.speed);
    if (!only_speed) {
      reject_local(speed.local_token, only_speed.error());
      return;
    }
    track(*only_speed, speed.local_token, true, now);
    return;
  }

  // Unpausing (or transitioning pause) sends SET_PAUSE and (when unpausing) SET_SPEED.
  auto first = port_->submit_pause(speed.target.paused);
  if (!first) {
    reject_local(speed.local_token, first.error());
    return;
  }
  track(*first, speed.local_token, true, now);
  if (!speed.target.paused) {
    auto second = port_->submit_speed(speed.target.speed);
    if (!second) {
      reject_local(speed.local_token, second.error());
      return;
    }
    track(*second, speed.local_token, true, now);
  }
}

void SyncDriver::track(std::uint64_t seq, std::uint64_t token, bool is_speed, TimeMs now) {
  if (is_speed && seq == 0) {
    return;  // the host learns the result at once, there is nothing to match later
  }
  pending_.push_back(
      PendingLocal{.seq = seq, .token = token, .is_speed = is_speed, .sent_ms = now});
}

void SyncDriver::reject_local(std::uint64_t token, Errc error) {
  events_.emplace_back(
      CommandRejected{.local_token = token, .by_host = false, .local_error = error});
}

void SyncDriver::execute_bundle(const mf3::core::TickBundle& bundle) {
  const mf3::core::ClientId self = port_->self_id();
  for (const mf3::core::BundleCmd& cmd : bundle.cmds) {
    ExecContext ctx{.tick = bundle.target_tick, .local = cmd.client_id == self, .local_token = 0};
    std::optional<TimeMs> wait_ms;
    if (ctx.local) {
      const auto it = std::ranges::find_if(pending_, [&](const PendingLocal& p) {
        return !p.is_speed && (self == 0 ? p.seq == 0 : p.seq == cmd.client_seq);
      });
      if (it != pending_.end()) {
        ctx.local_token = it->token;
        wait_ms = now_ >= it->sent_ms ? now_ - it->sent_ms : 0;
        pending_.erase(it);
      }
    }
    const mf3::core::Result<void> result = [&] {
      const ReplayScope scope;
      if (cmd.cmd_kind == mf3::core::CmdKind::SaveNow) {
        return handle_save_now(cmd, ctx);
      }
      return executor_.execute(cmd, ctx);
    }();
    if (!result) {
      events_.emplace_back(ExecFailed{.tick = bundle.target_tick,
                                      .client_id = cmd.client_id,
                                      .client_seq = cmd.client_seq,
                                      .error = result.error()});
    }
    if (cfg_.report_executed) {
      events_.emplace_back(CommandExecuted{.tick = bundle.target_tick,
                                           .client_id = cmd.client_id,
                                           .client_seq = cmd.client_seq,
                                           .kind = cmd.cmd_kind,
                                           .local = ctx.local,
                                           .ok = static_cast<bool>(result),
                                           .wait_ms = wait_ms});
    }
    fold(exec_digest_, bundle.target_tick);
    fold(exec_digest_, cmd.client_id);
    fold(exec_digest_, cmd.client_seq);
    fold(exec_digest_, result ? 1U : 0U);
    fold(exec_digest_, fnv1a64(cmd.cmd_data));
  }
}

void SyncDriver::start_tick(const mf3::core::TickBundle& bundle) {
  current_tick_ = bundle.target_tick;
  if (recorder_ != nullptr) {
    recorder_->record_tick(bundle);
  }
  if (!shown_state_ || *shown_state_ != std::pair(bundle.paused, bundle.sim_speed)) {
    shown_state_ = std::pair(bundle.paused, bundle.sim_speed);
    game_.show_sim_state_at(bundle.target_tick, bundle.paused, bundle.sim_speed);
  }
  if (autosave_ != nullptr) {
    autosave_->note_bundle(bundle);
  }
  execute_bundle(bundle);
  fold(exec_digest_, bundle.target_tick);
  fold(exec_digest_, (bundle.paused ? 0x100U : 0U) | bundle.sim_speed);

  const std::uint64_t steps = steps_for_tick(cfg_.tick_map, bundle.paused, bundle.sim_speed);
  if (autosave_ != nullptr && autosave_->holds_tick()) {
    held_steps_ = steps;
    saving_hold_ = true;  // pump() steps the tick once the save is over
    return;
  }
  run_steps(steps);
}

void SyncDriver::run_steps(std::uint64_t steps) {
  if (steps == 0) {
    stepping_ = true;  // finish_tick() below runs without waiting
    finish_tick();
    return;
  }
  if (const auto started = game_.begin_steps(steps); !started) {
    halt(HaltReason::StepFailure);
    return;
  }
  stepping_ = true;
}

void SyncDriver::cancel_autosave() {
  saving_hold_ = false;
  held_steps_ = 0;
  if (autosave_ != nullptr) {
    autosave_->cancel();
  }
}

mf3::core::Result<void> SyncDriver::handle_save_now(const mf3::core::BundleCmd& cmd,
                                                    const ExecContext& ctx) {
  if (autosave_ != nullptr) {
    return autosave_->on_save_now(ctx.tick, cmd, ctx.local, ctx.local_token);
  }
  // No autosave on this peer: same verdict as everywhere else, nothing is saved.
  const auto payload = mf3::core::parse_save_now(cmd.cmd_data);
  if (!payload) {
    return mf3::core::fail(payload.error());
  }
  if (cmd.client_id != mf3::core::kHostClientId) {
    return mf3::core::fail(Errc::BadValue);
  }
  return {};
}

void SyncDriver::send_save(const OutboundSave& save, TimeMs now) {
  if (autosave_ != nullptr) {
    autosave_->note_request(now);
  }
  // Only the host orders saves. A client's own autosave request is not answered with a file (its
  // game saves from the host's order); its game command waits for that order and is then released
  // so the game's autosave state completes (D-103).
  if (autosave_ == nullptr) {
    reject_local(save.local_token, Errc::OutOfOrder);
    return;
  }
  if (port_->self_id() != mf3::core::kHostClientId) {
    autosave_->note_client_request();
    autosave_->game_save_unused(now, save.local_token, true);
    return;
  }
  const SaveDecision decision = autosave_->plan_order(now, save.is_auto);
  if (!decision.submit) {
    autosave_->game_save_unused(now, save.local_token, false);  // the event says why
    return;
  }
  if (!submit_save_order(decision.payload, now, save.local_token)) {
    autosave_->game_save_unused(now, save.local_token, false);
  }
}

bool SyncDriver::submit_save_order(const mf3::core::SaveNowPayload& payload, TimeMs now,
                                   std::uint64_t game_token) {
  auto seq = port_->submit_command(
      port_->company(), mf3::net::OpaqueCommand{.cmd_kind = mf3::core::CmdKind::SaveNow,
                                                .payload = mf3::core::encode_save_now(payload),
                                                .bbox = std::nullopt});
  if (!seq) {
    autosave_->order_failed();
    return false;
  }
  // The game's command is kept by the controller, not tracked with the order: a rejected order
  // would otherwise drop it (D-103).
  autosave_->order_submitted(now, payload, game_token);
  track(*seq, 0, false, now);
  return true;
}

void SyncDriver::service_autosave(TimeMs now) {
  autosave_->service(now);
  if (port_->self_id() != mf3::core::kHostClientId || !port_->ready()) {
    return;
  }
  if (const auto order = autosave_->due_timer_order(now)) {
    static_cast<void>(submit_save_order(order->payload, now, 0));
  }
}

void SyncDriver::finish_tick() {
  stepping_ = false;
  last_completed_ = current_tick_;
  if (!port_->sums_due(current_tick_)) {
    return;
  }
  auto sums = sampler_.sample(current_tick_);
  std::erase_if(sums, [](const mf3::core::SumEntry& s) { return s.sum_id == kLaneExecDigest; });
  sums.push_back({.sum_id = kLaneExecDigest, .value = exec_digest_});
  std::ranges::stable_sort(sums, {}, &mf3::core::SumEntry::sum_id);
  const auto dup = std::ranges::unique(sums, {}, &mf3::core::SumEntry::sum_id);
  sums.erase(dup.begin(), dup.end());
  if (recorder_ != nullptr) {
    (void)recorder_->record_sums(current_tick_, sums);
  }
  if (const auto reported = port_->report_sums(current_tick_, std::move(sums)); !reported) {
    halt(HaltReason::StepFailure);
  }
}

}  // namespace mf3::sync
