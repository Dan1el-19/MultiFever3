#include "mf3/sync/sync_driver.hpp"

#include <algorithm>
#include <array>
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
  }
}

void SyncDriver::observe(const mf3::net::HostEvent& event) {
  if (const auto* d = std::get_if<mf3::net::HostDesyncDetected>(&event)) {
    notice_ = DesyncNote{.tick = d->tick, .sum_id = d->sum_id};
    if (recorder_ != nullptr) {
      recorder_->note_desync(d->tick, d->sum_id);
    }
  }
}

std::vector<SyncEvent> SyncDriver::take_events() {
  auto out = std::exchange(events_, {});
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

void SyncDriver::halt(HaltReason reason) {
  if (state_ == SyncState::Halted) {
    return;
  }
  state_ = SyncState::Halted;
  stepping_ = false;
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

void SyncDriver::pump(TimeMs now) {
  if (state_ == SyncState::Halted) {
    return;
  }
  port_->poll(now);
  for (const GateDrop& d : gate_.take_drops()) {
    events_.emplace_back(CommandDropped{.drop = d});
  }
  if (check_halted()) {
    return;
  }
  send_outbound();
  if (state_ != SyncState::Running) {
    return;
  }

  for (std::uint32_t i = 0; i < cfg_.max_ticks_per_pump; ++i) {
    if (stepping_) {
      if (!game_.steps_finished()) {
        break;
      }
      finish_tick();
      if (check_halted()) {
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
    if (state_ == SyncState::Halted) {
      return;
    }
  }
}

void SyncDriver::send_outbound() {
  auto items = gate_.drain();
  const bool accepting = state_ == SyncState::Running && port_->ready();
  for (Outbound& item : items) {
    if (accepting) {
      send_one(item);
      continue;
    }
    const std::uint64_t token = std::holds_alternative<OutboundCommand>(item)
                                    ? std::get<OutboundCommand>(item).command.local_token
                                    : std::get<OutboundSpeed>(item).local_token;
    reject_local(token, Errc::OutOfOrder);  // lobby, loading or halted
  }
}

void SyncDriver::send_one(Outbound& item) {
  if (auto* cmd = std::get_if<OutboundCommand>(&item)) {
    const std::uint64_t token = cmd->command.local_token;
    auto seq = port_->submit_command(
        port_->company(), mf3::net::OpaqueCommand{.cmd_kind = cmd->command.kind,
                                                  .payload = std::move(cmd->command.data),
                                                  .bbox = cmd->command.bbox});
    if (!seq) {
      reject_local(token, seq.error());
    } else {
      track(*seq, token, false);
    }
    return;
  }
  const auto& speed = std::get<OutboundSpeed>(item);
  // Unpausing needs two requests: SET_PAUSE(false) and SET_SPEED.
  auto first = port_->submit_pause(speed.target.paused);
  if (!first) {
    reject_local(speed.local_token, first.error());
    return;
  }
  track(*first, speed.local_token, true);
  if (!speed.target.paused) {
    auto second = port_->submit_speed(speed.target.speed);
    if (!second) {
      reject_local(speed.local_token, second.error());
      return;
    }
    track(*second, speed.local_token, true);
  }
}

void SyncDriver::track(std::uint64_t seq, std::uint64_t token, bool is_speed) {
  if (is_speed && seq == 0) {
    return;  // the host learns the result at once, there is nothing to match later
  }
  pending_.push_back(PendingLocal{.seq = seq, .token = token, .is_speed = is_speed});
}

void SyncDriver::reject_local(std::uint64_t token, Errc error) {
  events_.emplace_back(
      CommandRejected{.local_token = token, .by_host = false, .local_error = error});
}

void SyncDriver::execute_bundle(const mf3::core::TickBundle& bundle) {
  const mf3::core::ClientId self = port_->self_id();
  for (const mf3::core::BundleCmd& cmd : bundle.cmds) {
    ExecContext ctx{.tick = bundle.target_tick, .local = cmd.client_id == self, .local_token = 0};
    if (ctx.local) {
      const auto it = std::ranges::find_if(pending_, [&](const PendingLocal& p) {
        return !p.is_speed && (self == 0 ? p.seq == 0 : p.seq == cmd.client_seq);
      });
      if (it != pending_.end()) {
        ctx.local_token = it->token;
        pending_.erase(it);
      }
    }
    const mf3::core::Result<void> result = [&] {
      const ReplayScope scope;
      return executor_.execute(cmd, ctx);
    }();
    if (!result) {
      events_.emplace_back(ExecFailed{.tick = bundle.target_tick,
                                      .client_id = cmd.client_id,
                                      .client_seq = cmd.client_seq,
                                      .error = result.error()});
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
    game_.show_sim_state(bundle.paused, bundle.sim_speed);
  }
  execute_bundle(bundle);
  fold(exec_digest_, bundle.target_tick);
  fold(exec_digest_, (bundle.paused ? 0x100U : 0U) | bundle.sim_speed);

  const std::uint64_t steps = steps_for_tick(cfg_.tick_map, bundle.paused, bundle.sim_speed);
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
