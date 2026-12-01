#include "mf3/core/lockstep/sequencer.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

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
    : nonce_(nonce), next_tick_(first_tick), cfg_(cfg) {}

CmdAck Sequencer::submit(ClientId from, const CmdSubmit& cmd) {
  if (resync_) {
    return reject(cmd, CmdRejectReason::ResyncInProgress);
  }
  if (cmd.world_session_nonce != nonce_) {
    return reject(cmd, CmdRejectReason::InvalidNonce);
  }
  if (cmd.cmd_kind != CmdKind::ApiCmd) {
    return reject(cmd, CmdRejectReason::UnknownCmd);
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

TickBundle Sequencer::emit_next() {
  TickBundle b;
  b.world_session_nonce = nonce_;
  b.target_tick = next_tick_;
  b.granted_tick = next_tick_;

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

void Sequencer::reset(WorldNonce nonce, Tick first_tick) {
  nonce_ = nonce;
  next_tick_ = first_tick;
  pending_.clear();
  resync_ = false;
}

}  // namespace mf3::core
