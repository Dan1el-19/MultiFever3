#include "mf3/core/lockstep/sequencer.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

#include "mf3/core/cmd/save_now.hpp"

namespace mf3::core {
namespace {

CmdAck reject(const CmdSubmit& cmd, CmdRejectReason why) {
  CmdAck ack;
  ack.client_seq = cmd.client_seq;
  ack.accepted = false;
  ack.reject_reason = why;
  ack.scheduled_tick = 0;
  return ack;
}

}  // namespace

Sequencer::Sequencer(WorldNonce nonce, Tick first_tick, SequencerConfig cfg)
    : nonce_(nonce),
      next_tick_(first_tick),
      cfg_(cfg),
      paused_(cfg.initial_paused),
      sim_speed_(is_valid_sim_speed(cfg.initial_sim_speed) ? cfg.initial_sim_speed : 1) {}

CmdAck Sequencer::submit(ClientId from, const CmdSubmit& cmd) {
  if (resync_) {
    return reject(cmd, CmdRejectReason::ResyncInProgress);
  }
  if (cmd.world_session_nonce != nonce_) {
    return reject(cmd, CmdRejectReason::InvalidNonce);
  }
  if (cmd.cmd_kind != CmdKind::ApiCmd && cmd.cmd_kind != CmdKind::NativeCmd &&
      cmd.cmd_kind != CmdKind::SaveNow) {
    return reject(cmd, CmdRejectReason::UnknownCmd);
  }
  // A save is the host's decision (autosave timer, skip rules, slot): a client cannot order
  // every peer to write a file.
  if (cmd.cmd_kind == CmdKind::SaveNow && from != kHostClientId) {
    return reject(cmd, CmdRejectReason::PermissionDenied);
  }
  if (cmd.cmd_kind == CmdKind::SaveNow && !parse_save_now(cmd.cmd_data)) {
    return reject(cmd, CmdRejectReason::UnknownCmd);
  }
  // TODO(B3 / Phase 4): validate cmd.acting_company_id ownership against client's
  // assigned company (reject with CmdRejectReason::OwnershipDenied).
  const std::size_t effective_cmd_cap = std::min(cfg_.max_cmd_bytes, kMaxCmdData);
  if (cmd.cmd_data.size() > effective_cmd_cap) {
    return reject(cmd, CmdRejectReason::PayloadTooLarge);
  }

  const Tick tick = next_tick_ + cfg_.input_delay_ticks;
  Pending& slot = pending_[tick];
  if (slot.cmds.size() >= cfg_.max_commands_per_tick ||
      slot.data_bytes + cmd.cmd_data.size() > cfg_.max_cmd_bytes_per_tick) {
    if (slot.cmds.empty()) {
      pending_.erase(tick);  // do not leave an empty slot behind
    }
    return reject(cmd, CmdRejectReason::QueueFull);
  }

  BundleCmd bc;
  bc.acting_company_id = cmd.acting_company_id;
  bc.client_id = from;
  bc.client_seq = cmd.client_seq;
  bc.cmd_kind = cmd.cmd_kind;
  bc.cmd_data = cmd.cmd_data;
  slot.data_bytes += cmd.cmd_data.size();
  slot.cmds.push_back(std::move(bc));

  CmdAck ack;
  ack.client_seq = cmd.client_seq;
  ack.accepted = true;
  ack.reject_reason = CmdRejectReason::None;
  ack.scheduled_tick = tick;
  return ack;
}

Result<Tick> Sequencer::schedule_pause(bool paused) {
  if (resync_) {
    return fail(Errc::OutOfOrder);
  }
  const Tick scheduled = paused ? next_tick_ : next_tick_ + cfg_.input_delay_ticks;
  pending_sim_[scheduled].paused = paused;
  return scheduled;
}

Result<Tick> Sequencer::schedule_speed(std::uint8_t speed) {
  if (resync_) {
    return fail(Errc::OutOfOrder);
  }
  if (!is_valid_sim_speed(speed)) {
    return fail(Errc::BadValue);
  }
  const Tick scheduled = next_tick_ + cfg_.input_delay_ticks;
  pending_sim_[scheduled].sim_speed = speed;
  return scheduled;
}

TickBundle Sequencer::emit_next() {
  if (const auto sim_it = pending_sim_.find(next_tick_); sim_it != pending_sim_.end()) {
    const PendingSimChange change = sim_it->second;
    pending_sim_.erase(sim_it);
    paused_ = change.paused.value_or(paused_);
    sim_speed_ = change.sim_speed.value_or(sim_speed_);
  }

  TickBundle b;
  b.world_session_nonce = nonce_;
  b.target_tick = next_tick_;
  b.granted_tick = next_tick_;
  b.paused = paused_;
  b.sim_speed = sim_speed_;

  if (const auto it = pending_.find(next_tick_); it != pending_.end()) {
    b.cmds = std::move(it->second.cmds);
    pending_.erase(it);
    std::ranges::stable_sort(b.cmds, [](const BundleCmd& a, const BundleCmd& c) {
      return std::tie(a.acting_company_id, a.client_id, a.client_seq) <
             std::tie(c.acting_company_id, c.client_id, c.client_seq);
    });
  }
  ++next_tick_;
  return b;
}

std::size_t Sequencer::pending_command_count() const noexcept {
  std::size_t n = 0;
  for (const auto& [tick, slot] : pending_) {
    (void)tick;
    n += slot.cmds.size();
  }
  return n;
}

void Sequencer::reset(WorldNonce nonce, Tick first_tick) {
  nonce_ = nonce;
  next_tick_ = first_tick;
  pending_.clear();
  pending_sim_.clear();
  resync_ = false;
}

}  // namespace mf3::core
