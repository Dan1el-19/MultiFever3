#include "mf3/net/session.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

namespace mf3::net {
namespace {

constexpr std::size_t kMaxStoredChecksumTicks = 64;

Result<std::vector<ChecksumComponent>> normalize_components(
    std::vector<ChecksumComponent> components) {
  std::ranges::sort(components, {}, &ChecksumComponent::component_id);
  const auto dup = std::ranges::adjacent_find(
      components, [](const ChecksumComponent& a, const ChecksumComponent& b) {
        return a.component_id == b.component_id;
      });
  if (dup != components.end()) {
    return fail(Errc::DuplicateSum);
  }
  return components;
}

struct ChecksumDiff {
  std::uint16_t component_id = 0;
  std::uint64_t host_value = 0;
  std::uint64_t client_value = 0;
};

std::optional<ChecksumDiff> compare_checksums(std::uint64_t host_combined,
                                              std::span<const ChecksumComponent> host_comps,
                                              std::uint64_t client_combined,
                                              std::span<const ChecksumComponent> client_comps) {
  std::size_t i = 0;
  std::size_t j = 0;
  while (i < host_comps.size() && j < client_comps.size()) {
    if (host_comps[i].component_id == client_comps[j].component_id) {
      if (host_comps[i].value != client_comps[j].value) {
        return ChecksumDiff{
            .component_id = host_comps[i].component_id,
            .host_value = host_comps[i].value,
            .client_value = client_comps[j].value,
        };
      }
      ++i;
      ++j;
    } else if (host_comps[i].component_id < client_comps[j].component_id) {
      return ChecksumDiff{
          .component_id = host_comps[i].component_id,
          .host_value = host_comps[i].value,
          .client_value = 0,
      };
    } else {
      return ChecksumDiff{
          .component_id = client_comps[j].component_id,
          .host_value = 0,
          .client_value = client_comps[j].value,
      };
    }
  }
  if (i < host_comps.size()) {
    return ChecksumDiff{
        .component_id = host_comps[i].component_id,
        .host_value = host_comps[i].value,
        .client_value = 0,
    };
  }
  if (j < client_comps.size()) {
    return ChecksumDiff{
        .component_id = client_comps[j].component_id,
        .host_value = 0,
        .client_value = client_comps[j].value,
    };
  }
  if (host_combined != client_combined) {
    return ChecksumDiff{
        .component_id = 0,
        .host_value = host_combined,
        .client_value = client_combined,
    };
  }
  return std::nullopt;
}

}  // namespace

// ---- LockstepHost ----------------------------------------------------------

LockstepHost::LockstepHost(ITransport& transport, HostConfig config)
    : transport_(transport),
      cfg_(config),
      next_tick_(config.start_tick),
      paused_(config.initial_paused),
      sim_speed_(is_valid_sim_speed(config.initial_sim_speed) ? config.initial_sim_speed : 1) {}

void LockstepHost::poll(TimeMs now_ms) {
  poll_scratch_.clear();
  transport_.poll(poll_scratch_);
  for (const TransportEvent& ev : poll_scratch_) {
    handle_transport_event(ev, now_ms);
  }
  check_timeouts_and_heartbeats(now_ms);
}

void LockstepHost::handle_transport_event(const TransportEvent& ev, TimeMs now_ms) {
  if (const auto* conn = std::get_if<PeerConnected>(&ev)) {
    PeerSlot slot;
    slot.peer = conn->peer;
    slot.phase = PeerPhase::AwaitingHello;
    slot.connected_at_ms = now_ms;
    slot.last_activity_ms = now_ms;
    slot.last_ping_sent_ms = now_ms;
    peers_[conn->peer] = std::move(slot);
    return;
  }

  if (const auto* disc = std::get_if<PeerDisconnected>(&ev)) {
    if (peers_.contains(disc->peer)) {
      drop_peer(disc->peer, DisconnectReason::Normal, false, "transport closed");
    }
    return;
  }

  if (const auto* msg = std::get_if<MessageReceived>(&ev)) {
    const auto it = peers_.find(msg->peer);
    if (it == peers_.end()) {
      return;
    }
    handle_raw_message(it->second, msg->channel, msg->payload, now_ms);
  }
}

void LockstepHost::handle_raw_message(PeerSlot& slot, Channel /*channel*/,
                                      std::span<const std::uint8_t> bytes, TimeMs now_ms) {
  const bool pre_handshake = slot.phase == PeerPhase::AwaitingHello;
  const std::uint32_t limit = pre_handshake ? kPreHandshakeMaxPayload : kMaxPayload;

  if (pre_handshake) {
    const auto hdr = decode_header(bytes, /*enforce_version=*/false, limit);
    if (!hdr) {
      drop_peer(slot.peer, DisconnectReason::ProtoError, false, "malformed pre-handshake header");
      return;
    }
    if (hdr->msg_type != MsgType::HelloReq) {
      drop_peer(slot.peer, DisconnectReason::ProtoError, false, "expected HelloReq");
      return;
    }
    if (hdr->proto_ver != kProtocolVersion) {
      HelloReject rej;
      rej.reason = RejectReason::ProtoMismatch;
      rej.host_proto_ver = kProtocolVersion;
      rej.message = "protocol version mismatch";
      send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, rej);
      events_.emplace_back(
          HostClientRejected{.peer = slot.peer, .reason = RejectReason::ProtoMismatch});
      const PeerId peer = slot.peer;
      peers_.erase(peer);
      transport_.disconnect(peer, static_cast<std::uint16_t>(RejectReason::ProtoMismatch));
      return;
    }
  }

  const auto decoded = decode_packet(bytes, /*enforce_version=*/true, limit);
  if (!decoded) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, !pre_handshake, "packet decode error");
    return;
  }
  slot.last_activity_ms = now_ms;

  const auto& message = decoded->message;
  if (const auto* hello = std::get_if<HelloReq>(&message)) {
    handle_hello(slot, *hello, now_ms);
  } else if (const auto* ready = std::get_if<JoinReady>(&message)) {
    handle_join_ready(slot, *ready);
  } else if (const auto* cmd = std::get_if<CmdSubmit>(&message)) {
    handle_cmd_submit(slot, *cmd);
  } else if (const auto* tick_ack = std::get_if<TickAck>(&message)) {
    handle_tick_ack(slot, *tick_ack);
  } else if (const auto* sim_req = std::get_if<SimControlReq>(&message)) {
    handle_sim_control_req(slot, *sim_req);
  } else if (const auto* checksum = std::get_if<StateChecksum>(&message)) {
    handle_state_checksum(slot, *checksum);
  } else if (const auto* ping = std::get_if<HeartbeatPing>(&message)) {
    handle_heartbeat_ping(slot, *ping);
  } else if (const auto* pong = std::get_if<HeartbeatPong>(&message)) {
    handle_heartbeat_pong(slot, *pong, now_ms);
  } else if (const auto* disc = std::get_if<Disconnect>(&message)) {
    handle_disconnect_msg(slot, *disc);
  } else {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "unexpected client message");
  }
}

void LockstepHost::handle_hello(PeerSlot& slot, const HelloReq& req, TimeMs now_ms) {
  if (slot.phase != PeerPhase::AwaitingHello) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "duplicate HelloReq");
    return;
  }

  const auto reject = [&](RejectReason reason, std::string_view text) {
    HelloReject rej;
    rej.reason = reason;
    rej.host_proto_ver = kProtocolVersion;
    rej.message = std::string(text);
    send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, rej);
    events_.emplace_back(HostClientRejected{.peer = slot.peer, .reason = reason});
    const PeerId peer = slot.peer;
    peers_.erase(peer);
    transport_.disconnect(peer, static_cast<std::uint16_t>(reason));
  };

  if (cfg_.fail_closed) {
    reject(RejectReason::FailClosed, "host is in fail-closed state");
    return;
  }
  if (!is_valid_player_name(req.player_name)) {
    reject(RejectReason::BadHandshake, "invalid player name");
    return;
  }
  if (client_to_peer_.size() >= cfg_.max_clients) {
    reject(RejectReason::ServerFull, "server full");
    return;
  }
  if (req.game_build != cfg_.game_build) {
    reject(RejectReason::BuildMismatch, "game build mismatch");
    return;
  }
  if (req.bridge_sha256 != cfg_.bridge_sha256) {
    reject(RejectReason::BridgeHashMismatch, "mf3_bridge hash mismatch");
    return;
  }
  if (req.mod_set_sha256 != cfg_.mod_set_sha256) {
    reject(RejectReason::ModMismatch, "mod set mismatch");
    return;
  }

  const bool save_matches = req.has_local_save && req.save_sha256 == cfg_.save_sha256;
  if (cfg_.require_matching_save && !save_matches) {
    reject(RejectReason::SaveMismatch, "save hash mismatch");
    return;
  }

  const ClientId cid = next_client_id_++;
  const std::vector<PeerInfo> existing_peers = active_peers();

  slot.client_id = cid;
  slot.company_id = cfg_.default_company_id;
  slot.player_name = req.player_name;
  slot.phase = save_matches ? PeerPhase::AwaitingReady : PeerPhase::AwaitingSaveTransfer;
  slot.last_activity_ms = now_ms;
  slot.last_ping_sent_ms = now_ms;
  client_to_peer_[cid] = slot.peer;

  HelloAccept accept;
  accept.client_id = cid;
  accept.assigned_company_id = slot.company_id;
  accept.world_session_nonce = cfg_.world_session_nonce;
  accept.lua_seed = cfg_.lua_seed;
  accept.start_tick = next_tick_;
  accept.input_delay_ticks = cfg_.input_delay_ticks;
  accept.checksum_interval_ticks = cfg_.checksum_interval_ticks;
  accept.tick_rate_hz = cfg_.tick_rate_hz;
  accept.sim_speed = sim_speed_;
  accept.paused = paused_;
  accept.save_sha256 = cfg_.save_sha256;
  accept.need_save_transfer = !save_matches;
  accept.peers = existing_peers;
  send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, accept);

  events_.emplace_back(HostClientAccepted{
      .client_id = cid,
      .peer = slot.peer,
      .player_name = slot.player_name,
      .need_save_transfer = !save_matches,
  });
}

void LockstepHost::handle_join_ready(PeerSlot& slot, const JoinReady& msg) {
  if (slot.phase != PeerPhase::AwaitingReady && slot.phase != PeerPhase::AwaitingSaveTransfer) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "unexpected JoinReady");
    return;
  }
  if (msg.world_session_nonce != cfg_.world_session_nonce) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "wrong nonce in JoinReady");
    return;
  }
  if (!msg.ok || msg.loaded_save_sha256 != cfg_.save_sha256) {
    drop_peer(slot.peer, DisconnectReason::SyncFailed, true, "save verification failed");
    return;
  }

  const Tick join_tick = next_tick_;
  slot.phase = PeerPhase::Running;
  slot.next_expected_tick = join_tick;

  SessionStart start;
  start.world_session_nonce = cfg_.world_session_nonce;
  start.start_tick = join_tick;
  start.paused = paused_;
  start.sim_speed = sim_speed_;
  send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, start);

  PeerJoined joined;
  joined.peer = PeerInfo{
      .client_id = slot.client_id,
      .company_id = slot.company_id,
      .player_name = slot.player_name,
  };
  joined.join_tick = join_tick;

  for (const auto& [peer_id, other] : peers_) {
    if (other.phase == PeerPhase::Running && peer_id != slot.peer) {
      send_msg(peer_id, Channel::Control, DeliveryMode::ReliableOrdered, joined);
    }
  }

  events_.emplace_back(HostClientReady{.client_id = slot.client_id, .join_tick = join_tick});
}

void LockstepHost::handle_cmd_submit(PeerSlot& slot, const CmdSubmit& msg) {
  const auto send_ack = [&](bool accepted, CmdRejectReason reason, Tick scheduled) {
    CmdAck ack;
    ack.world_session_nonce = cfg_.world_session_nonce;
    ack.client_seq = msg.client_seq;
    ack.accepted = accepted;
    ack.reject_reason = reason;
    ack.scheduled_tick = scheduled;
    send_msg(slot.peer, Channel::Lockstep, DeliveryMode::ReliableOrdered, ack);
  };

  if (slot.phase != PeerPhase::Running) {
    send_ack(false, CmdRejectReason::NotReady, 0);
    return;
  }
  if (desync_detected_) {
    send_ack(false, CmdRejectReason::DesyncHalted, 0);
    return;
  }
  if (msg.world_session_nonce != cfg_.world_session_nonce) {
    send_ack(false, CmdRejectReason::InvalidNonce, 0);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    send_ack(false, CmdRejectReason::OutOfOrderSeq, 0);
    return;
  }
  slot.last_client_seq = msg.client_seq;
  if (msg.command.payload.size() > kMaxOpaqueCmdBytes) {
    send_ack(false, CmdRejectReason::PayloadTooLarge, 0);
    return;
  }

  const Tick scheduled = next_tick_ + cfg_.input_delay_ticks;
  PendingTickCmds& bucket = pending_cmds_[scheduled];
  if (bucket.cmds.size() >= kMaxBundleCommands ||
      bucket.payload_bytes + msg.command.payload.size() > kMaxBundleCmdBytes) {
    if (bucket.cmds.empty()) {
      pending_cmds_.erase(scheduled);
    }
    send_ack(false, CmdRejectReason::QueueFull, 0);
    return;
  }

  bucket.payload_bytes += msg.command.payload.size();
  bucket.cmds.push_back(ScheduledCommand{
      .acting_company_id = msg.acting_company_id,
      .client_id = slot.client_id,
      .client_seq = msg.client_seq,
      .command = msg.command,
  });
  send_ack(true, CmdRejectReason::None, scheduled);
}

void LockstepHost::handle_tick_ack(PeerSlot& slot, const TickAck& msg) {
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "TickAck before Running");
    return;
  }
  if (msg.world_session_nonce != cfg_.world_session_nonce) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "wrong nonce in TickAck");
    return;
  }
  if (msg.completed_tick != slot.next_expected_tick || msg.completed_tick >= next_tick_) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "out of order TickAck");
    return;
  }
  ++slot.next_expected_tick;
}

void LockstepHost::handle_sim_control_req(PeerSlot& slot, const SimControlReq& msg) {
  const auto send_ack = [&](bool accepted, CmdRejectReason reason, Tick scheduled) {
    CmdAck ack;
    ack.world_session_nonce = cfg_.world_session_nonce;
    ack.client_seq = msg.client_seq;
    ack.accepted = accepted;
    ack.reject_reason = reason;
    ack.scheduled_tick = scheduled;
    send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, ack);
  };

  if (slot.phase != PeerPhase::Running) {
    send_ack(false, CmdRejectReason::NotReady, 0);
    return;
  }
  if (desync_detected_) {
    send_ack(false, CmdRejectReason::DesyncHalted, 0);
    return;
  }
  if (msg.world_session_nonce != cfg_.world_session_nonce) {
    send_ack(false, CmdRejectReason::InvalidNonce, 0);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    send_ack(false, CmdRejectReason::OutOfOrderSeq, 0);
    return;
  }
  slot.last_client_seq = msg.client_seq;

  const bool allowed = (cfg_.sim_control_policy == SimControlPolicy::Anyone) ||
                       (cfg_.sim_control_policy == SimControlPolicy::AnyCanPause &&
                        msg.action == SimControlAction::SetPause);
  if (!allowed) {
    send_ack(false, CmdRejectReason::PermissionDenied, 0);
    return;
  }

  if (msg.action == SimControlAction::SetPause) {
    const bool want_pause = msg.value == 1;
    const Tick scheduled = want_pause ? next_tick_ : next_tick_ + cfg_.input_delay_ticks;
    pending_sim_changes_[scheduled].paused = want_pause;
    send_ack(true, CmdRejectReason::None, scheduled);
  } else {
    const Tick scheduled = next_tick_ + cfg_.input_delay_ticks;
    pending_sim_changes_[scheduled].sim_speed = msg.value;
    send_ack(true, CmdRejectReason::None, scheduled);
  }
}

void LockstepHost::handle_state_checksum(PeerSlot& slot, const StateChecksum& msg) {
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "StateChecksum before Running");
    return;
  }
  if (msg.world_session_nonce != cfg_.world_session_nonce) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "wrong nonce in StateChecksum");
    return;
  }
  auto norm = normalize_components(msg.components);
  if (!norm) {
    drop_peer(slot.peer, DisconnectReason::ProtoError, true, "duplicate checksum component");
    return;
  }

  StoredChecksum client_sum{.combined_hash = msg.combined_hash, .components = std::move(*norm)};
  if (const auto h_it = host_checksums_.find(msg.tick); h_it != host_checksums_.end()) {
    check_checksum_pair(msg.tick, slot.client_id, h_it->second, client_sum);
  } else {
    waiting_client_checksums_[{msg.tick, slot.client_id}] = std::move(client_sum);
  }
  prune_checksums();
}

void LockstepHost::handle_heartbeat_ping(const PeerSlot& slot, const HeartbeatPing& msg) {
  HeartbeatPong pong;
  pong.ping_id = msg.ping_id;
  pong.echo_sender_time_ms = msg.sender_time_ms;
  pong.completed_tick = next_tick_ > cfg_.start_tick ? next_tick_ - 1 : cfg_.start_tick;
  send_msg(slot.peer, Channel::Control, DeliveryMode::ReliableOrdered, pong);
}

void LockstepHost::handle_heartbeat_pong(PeerSlot& slot, const HeartbeatPong& msg, TimeMs now_ms) {
  if (now_ms >= msg.echo_sender_time_ms) {
    slot.last_rtt_ms = static_cast<std::uint32_t>(
        std::min<TimeMs>(now_ms - msg.echo_sender_time_ms, 0xFFFFFFFFULL));
  }
}

void LockstepHost::handle_disconnect_msg(PeerSlot& slot, const Disconnect& msg) {
  drop_peer(slot.peer, msg.reason, false, msg.message);
}

Result<Tick> LockstepHost::submit_local_command(CompanyId acting_company_id,
                                                OpaqueCommand command) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > kMaxOpaqueCmdBytes) {
    return fail(Errc::TooLarge);
  }
  const Tick scheduled = next_tick_ + cfg_.input_delay_ticks;
  PendingTickCmds& bucket = pending_cmds_[scheduled];
  if (bucket.cmds.size() >= kMaxBundleCommands ||
      bucket.payload_bytes + command.payload.size() > kMaxBundleCmdBytes) {
    if (bucket.cmds.empty()) {
      pending_cmds_.erase(scheduled);
    }
    return fail(Errc::TooLarge);
  }

  bucket.payload_bytes += command.payload.size();
  bucket.cmds.push_back(ScheduledCommand{
      .acting_company_id = acting_company_id,
      .client_id = kHostClientId,
      .client_seq = ++host_seq_,
      .command = std::move(command),
  });
  return scheduled;
}

Result<Tick> LockstepHost::set_pause(bool paused) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  const Tick scheduled = paused ? next_tick_ : next_tick_ + cfg_.input_delay_ticks;
  pending_sim_changes_[scheduled].paused = paused;
  return scheduled;
}

Result<Tick> LockstepHost::set_speed(std::uint8_t speed) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  if (!is_valid_sim_speed(speed)) {
    return fail(Errc::BadValue);
  }
  const Tick scheduled = next_tick_ + cfg_.input_delay_ticks;
  pending_sim_changes_[scheduled].sim_speed = speed;
  return scheduled;
}

bool LockstepHost::can_advance_tick() const noexcept {
  if (desync_detected_) {
    return false;
  }
  for (const auto& entry : peers_) {
    const PeerSlot& slot = entry.second;
    if (slot.phase != PeerPhase::Running) {
      continue;
    }
    if (next_tick_ >= slot.next_expected_tick &&
        next_tick_ - slot.next_expected_tick >= cfg_.max_lead_ticks) {
      return false;
    }
  }
  return true;
}

Result<TickBundle> LockstepHost::advance_tick() {
  if (!can_advance_tick()) {
    return fail(Errc::OutOfOrder);
  }

  if (const auto sim_it = pending_sim_changes_.find(next_tick_);
      sim_it != pending_sim_changes_.end()) {
    const PendingSimChange pending = sim_it->second;
    pending_sim_changes_.erase(sim_it);
    const bool target_paused = pending.paused.value_or(paused_);
    const std::uint8_t target_speed = pending.sim_speed.value_or(sim_speed_);
    if (target_paused != paused_ || target_speed != sim_speed_) {
      paused_ = target_paused;
      sim_speed_ = target_speed;
      events_.emplace_back(HostSimControlChanged{
          .effective_tick = next_tick_,
          .paused = paused_,
          .sim_speed = sim_speed_,
      });
    }
  }

  TickBundle bundle;
  bundle.world_session_nonce = cfg_.world_session_nonce;
  bundle.target_tick = next_tick_;
  bundle.granted_tick = next_tick_;
  bundle.paused = paused_;
  bundle.sim_speed = sim_speed_;

  if (const auto cmd_it = pending_cmds_.find(next_tick_); cmd_it != pending_cmds_.end()) {
    bundle.cmds = std::move(cmd_it->second.cmds);
    pending_cmds_.erase(cmd_it);
    std::ranges::stable_sort(bundle.cmds, [](const ScheduledCommand& a, const ScheduledCommand& b) {
      return std::tie(a.acting_company_id, a.client_id, a.client_seq) <
             std::tie(b.acting_company_id, b.client_id, b.client_seq);
    });
  }

  ++next_tick_;
  broadcast_running(Channel::Lockstep, bundle);
  return bundle;
}

Result<void> LockstepHost::record_local_checksum(Tick tick, std::uint64_t combined_hash,
                                                 std::vector<ChecksumComponent> components) {
  auto norm = normalize_components(std::move(components));
  if (!norm) {
    return fail(norm.error());
  }

  StoredChecksum host_sum{.combined_hash = combined_hash, .components = std::move(*norm)};
  auto it = waiting_client_checksums_.lower_bound({tick, 0});
  while (it != waiting_client_checksums_.end() && it->first.first == tick) {
    check_checksum_pair(tick, it->first.second, host_sum, it->second);
    it = waiting_client_checksums_.erase(it);
  }
  host_checksums_[tick] = std::move(host_sum);
  prune_checksums();
  return {};
}

Result<void> LockstepHost::send_save_data(ClientId client_id,
                                          std::span<const std::uint8_t> save_bytes,
                                          const Hash256& save_sha256, std::size_t chunk_size) {
  if (chunk_size == 0 || chunk_size > kMaxSaveChunkBytes) {
    return fail(Errc::BadValue);
  }
  const auto map_it = client_to_peer_.find(client_id);
  if (map_it == client_to_peer_.end()) {
    return fail(Errc::UnknownClient);
  }
  const auto peer_it = peers_.find(map_it->second);
  if (peer_it == peers_.end() || peer_it->second.phase != PeerPhase::AwaitingSaveTransfer) {
    return fail(Errc::OutOfOrder);
  }

  const std::uint64_t transfer_id = next_transfer_id_++;
  SaveTransferStart start;
  start.transfer_id = transfer_id;
  start.new_world_session_nonce = cfg_.world_session_nonce;
  start.start_tick = next_tick_;
  start.total_bytes = save_bytes.size();
  start.save_sha256 = save_sha256;
  send_msg(peer_it->first, Channel::Bulk, DeliveryMode::ReliableOrdered, start);

  std::size_t offset = 0;
  while (offset < save_bytes.size()) {
    const std::size_t n = std::min(chunk_size, save_bytes.size() - offset);
    SaveTransferChunk chunk;
    chunk.transfer_id = transfer_id;
    chunk.byte_offset = offset;
    const auto slice = save_bytes.subspan(offset, n);
    chunk.data.assign(slice.begin(), slice.end());
    send_msg(peer_it->first, Channel::Bulk, DeliveryMode::ReliableOrdered, chunk);
    offset += n;
  }

  SaveTransferEnd end;
  end.transfer_id = transfer_id;
  send_msg(peer_it->first, Channel::Bulk, DeliveryMode::ReliableOrdered, end);
  return {};
}

Result<void> LockstepHost::kick(ClientId client_id, DisconnectReason reason,
                                std::string_view message) {
  const auto map_it = client_to_peer_.find(client_id);
  if (map_it == client_to_peer_.end()) {
    return fail(Errc::UnknownClient);
  }
  drop_peer(map_it->second, reason, true, message);
  return {};
}

void LockstepHost::shutdown(std::string_view message) {
  std::vector<PeerId> all_peers;
  all_peers.reserve(peers_.size());
  for (const auto& entry : peers_) {
    all_peers.push_back(entry.first);
  }
  for (const PeerId peer_id : all_peers) {
    drop_peer(peer_id, DisconnectReason::HostShutdown, true, message);
  }
}

std::size_t LockstepHost::active_client_count() const noexcept {
  std::size_t count = 0;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::Running) {
      ++count;
    }
  }
  return count;
}

std::vector<PeerInfo> LockstepHost::active_peers() const {
  std::vector<PeerInfo> out;
  for (const auto& entry : peers_) {
    const PeerSlot& slot = entry.second;
    if (slot.phase == PeerPhase::Running) {
      out.push_back(PeerInfo{
          .client_id = slot.client_id,
          .company_id = slot.company_id,
          .player_name = slot.player_name,
      });
    }
  }
  return out;
}

std::optional<Tick> LockstepHost::slowest_client_tick() const noexcept {
  std::optional<Tick> slowest;
  for (const auto& entry : peers_) {
    const PeerSlot& slot = entry.second;
    if (slot.phase != PeerPhase::Running) {
      continue;
    }
    if (!slowest || slot.next_expected_tick < *slowest) {
      slowest = slot.next_expected_tick;
    }
  }
  return slowest;
}

std::vector<HostEvent> LockstepHost::take_events() {
  std::vector<HostEvent> out;
  out.swap(events_);
  return out;
}

void LockstepHost::drop_peer(PeerId peer, DisconnectReason reason, bool send_disconnect,
                             std::string_view text) {
  const auto it = peers_.find(peer);
  if (it == peers_.end()) {
    return;
  }
  const ClientId cid = it->second.client_id;
  const bool was_running = it->second.phase == PeerPhase::Running;

  if (send_disconnect) {
    Disconnect disc;
    disc.reason = reason;
    disc.message = std::string(text);
    send_msg(peer, Channel::Control, DeliveryMode::ReliableOrdered, disc);
  }

  peers_.erase(it);
  if (cid != 0) {
    client_to_peer_.erase(cid);
  }
  transport_.disconnect(peer, static_cast<std::uint16_t>(reason));

  if (cid != 0) {
    events_.emplace_back(HostClientDisconnected{.client_id = cid, .reason = reason});
  }
  if (was_running) {
    PeerLeft left;
    left.client_id = cid;
    left.reason = reason;
    left.leave_tick = next_tick_;
    broadcast_running(Channel::Control, left);
    if (cfg_.pause_on_client_disconnect && !paused_) {
      pending_sim_changes_[next_tick_].paused = true;
    }
  }
}

void LockstepHost::broadcast_running(Channel channel, const Message& msg) {
  const auto encoded = encode_packet(msg);
  if (!encoded) {
    return;
  }
  for (const auto& [peer_id, slot] : peers_) {
    if (slot.phase == PeerPhase::Running) {
      (void)transport_.send(peer_id, channel, DeliveryMode::ReliableOrdered, *encoded);
    }
  }
}

void LockstepHost::send_msg(PeerId peer, Channel channel, DeliveryMode mode, const Message& msg) {
  const auto encoded = encode_packet(msg);
  if (!encoded) {
    return;
  }
  (void)transport_.send(peer, channel, mode, *encoded);
}

void LockstepHost::check_checksum_pair(Tick tick, ClientId client_id,
                                       const StoredChecksum& host_sum,
                                       const StoredChecksum& client_sum) {
  const auto diff = compare_checksums(host_sum.combined_hash, host_sum.components,
                                      client_sum.combined_hash, client_sum.components);
  if (!diff) {
    return;
  }
  desync_detected_ = true;

  DesyncNotice notice;
  notice.world_session_nonce = cfg_.world_session_nonce;
  notice.tick = tick;
  notice.diverging_client_id = client_id;
  notice.first_diverging_component_id = diff->component_id;
  notice.host_value = diff->host_value;
  notice.client_value = diff->client_value;
  broadcast_running(Channel::Control, notice);

  events_.emplace_back(HostDesyncDetected{
      .tick = tick,
      .client_id = client_id,
      .component_id = diff->component_id,
      .host_value = diff->host_value,
      .client_value = diff->client_value,
  });
}

void LockstepHost::prune_checksums() {
  while (host_checksums_.size() > kMaxStoredChecksumTicks) {
    const Tick oldest = host_checksums_.begin()->first;
    host_checksums_.erase(host_checksums_.begin());
    waiting_client_checksums_.erase(waiting_client_checksums_.begin(),
                                    waiting_client_checksums_.lower_bound({oldest + 1, 0}));
  }
}

void LockstepHost::check_timeouts_and_heartbeats(TimeMs now_ms) {
  std::vector<PeerId> timed_out;
  for (auto& [peer_id, slot] : peers_) {
    if (slot.phase == PeerPhase::AwaitingHello) {
      if (now_ms >= slot.connected_at_ms &&
          now_ms - slot.connected_at_ms >= cfg_.handshake_timeout_ms) {
        timed_out.push_back(peer_id);
      }
      continue;
    }

    if (now_ms >= slot.last_activity_ms && now_ms - slot.last_activity_ms >= cfg_.idle_timeout_ms) {
      timed_out.push_back(peer_id);
      continue;
    }

    if (cfg_.heartbeat_interval_ms != 0 && now_ms >= slot.last_ping_sent_ms &&
        now_ms - slot.last_ping_sent_ms >= cfg_.heartbeat_interval_ms) {
      slot.last_ping_sent_ms = now_ms;
      HeartbeatPing ping;
      ping.ping_id = next_ping_id_++;
      ping.sender_time_ms = now_ms;
      send_msg(peer_id, Channel::Control, DeliveryMode::ReliableOrdered, ping);
    }
  }

  for (const PeerId peer_id : timed_out) {
    drop_peer(peer_id, DisconnectReason::Timeout, true, "connection timed out");
  }
}

// ---- LockstepClient --------------------------------------------------------

LockstepClient::LockstepClient(ITransport& transport, ClientConfig config)
    : transport_(transport), cfg_(std::move(config)) {}

Result<void> LockstepClient::connect(PeerId host_peer, TimeMs now_ms) {
  if (state_ != ClientState::Idle) {
    return fail(Errc::OutOfOrder);
  }
  if (host_peer == kInvalidPeer || !transport_.is_connected(host_peer)) {
    return fail(Errc::Closed);
  }

  host_peer_ = host_peer;
  last_activity_ms_ = now_ms;
  last_ping_sent_ms_ = now_ms;

  HelloReq req;
  req.game_build = cfg_.game_build;
  req.mf3_version = cfg_.mf3_version;
  req.bridge_sha256 = cfg_.bridge_sha256;
  req.mod_set_sha256 = cfg_.mod_set_sha256;
  if (cfg_.local_save_sha256) {
    req.has_local_save = true;
    req.save_sha256 = *cfg_.local_save_sha256;
  }
  req.player_name = cfg_.player_name;
  req.client_caps = cfg_.client_caps;

  if (const auto res = send_msg(Channel::Control, DeliveryMode::ReliableOrdered, req); !res) {
    return fail(res.error());
  }
  state_ = ClientState::HandshakeSent;
  return {};
}

void LockstepClient::poll(TimeMs now_ms) {
  poll_scratch_.clear();
  transport_.poll(poll_scratch_);

  for (const TransportEvent& ev : poll_scratch_) {
    if (std::holds_alternative<PeerConnected>(ev)) {
      continue;
    }
    if (const auto* disc = std::get_if<PeerDisconnected>(&ev)) {
      if (disc->peer == host_peer_ && state_ != ClientState::Disconnected &&
          state_ != ClientState::Rejected) {
        transition_disconnected(DisconnectReason::Normal, "connection closed by host", false);
      }
      continue;
    }
    if (const auto* msg = std::get_if<MessageReceived>(&ev);
        msg != nullptr && msg->peer == host_peer_ && state_ != ClientState::Disconnected &&
        state_ != ClientState::Rejected) {
      handle_raw_message(msg->channel, msg->payload, now_ms);
    }
  }

  const bool active = state_ == ClientState::HandshakeSent ||
                      state_ == ClientState::AwaitingSaveTransfer ||
                      state_ == ClientState::LoadingSave || state_ == ClientState::WaitingStart ||
                      state_ == ClientState::Running;
  if (!active) {
    return;
  }

  if (cfg_.idle_timeout_ms != 0 && now_ms >= last_activity_ms_ &&
      now_ms - last_activity_ms_ >= cfg_.idle_timeout_ms) {
    transition_disconnected(DisconnectReason::Timeout, "host timed out", true);
    return;
  }

  if (state_ != ClientState::HandshakeSent && cfg_.heartbeat_interval_ms != 0 &&
      now_ms >= last_ping_sent_ms_ && now_ms - last_ping_sent_ms_ >= cfg_.heartbeat_interval_ms) {
    last_ping_sent_ms_ = now_ms;
    HeartbeatPing ping;
    ping.ping_id = next_ping_id_++;
    ping.sender_time_ms = now_ms;
    (void)send_msg(Channel::Control, DeliveryMode::ReliableOrdered, ping);
  }
}

void LockstepClient::handle_raw_message(Channel /*channel*/, std::span<const std::uint8_t> bytes,
                                        TimeMs now_ms) {
  const bool pre_handshake = state_ == ClientState::HandshakeSent;
  auto decoded = decode_packet(bytes, /*enforce_version=*/!pre_handshake, kMaxPayload);
  if (!decoded) {
    fail_protocol("invalid packet from host");
    return;
  }
  last_activity_ms_ = now_ms;

  const PacketHeader header = decoded->header;
  auto& message = decoded->message;

  if (const auto* reject = std::get_if<HelloReject>(&message)) {
    handle_hello_reject(header, *reject);
    return;
  }
  if (pre_handshake && header.proto_ver != kProtocolVersion) {
    fail_protocol("unexpected protocol version");
    return;
  }

  if (const auto* accept = std::get_if<HelloAccept>(&message)) {
    handle_hello_accept(*accept);
  } else if (const auto* start = std::get_if<SessionStart>(&message)) {
    handle_session_start(*start);
  } else if (auto* bundle = std::get_if<TickBundle>(&message)) {
    handle_tick_bundle(std::move(*bundle));
  } else if (const auto* cmd_ack = std::get_if<CmdAck>(&message)) {
    if (cmd_ack->world_session_nonce != nonce_) {
      fail_protocol("wrong nonce in CmdAck");
      return;
    }
    events_.emplace_back(ClientCommandAcked{
        .client_seq = cmd_ack->client_seq,
        .accepted = cmd_ack->accepted,
        .reject_reason = cmd_ack->reject_reason,
        .scheduled_tick = cmd_ack->scheduled_tick,
    });
  } else if (const auto* joined = std::get_if<PeerJoined>(&message)) {
    peers_.push_back(joined->peer);
    events_.emplace_back(ClientPeerJoined{.peer = joined->peer, .join_tick = joined->join_tick});
  } else if (const auto* left = std::get_if<PeerLeft>(&message)) {
    std::erase_if(peers_, [&](const PeerInfo& p) { return p.client_id == left->client_id; });
    events_.emplace_back(ClientPeerLeft{
        .client_id = left->client_id,
        .reason = left->reason,
        .leave_tick = left->leave_tick,
    });
  } else if (const auto* desync = std::get_if<DesyncNotice>(&message)) {
    if (desync->world_session_nonce != nonce_) {
      fail_protocol("wrong nonce in DesyncNotice");
      return;
    }
    state_ = ClientState::Desynced;
    events_.emplace_back(ClientDesyncNoticed{
        .tick = desync->tick,
        .diverging_client_id = desync->diverging_client_id,
        .component_id = desync->first_diverging_component_id,
        .host_value = desync->host_value,
        .client_value = desync->client_value,
    });
  } else if (const auto* save_start = std::get_if<SaveTransferStart>(&message)) {
    handle_save_start(*save_start);
  } else if (const auto* save_chunk = std::get_if<SaveTransferChunk>(&message)) {
    handle_save_chunk(*save_chunk);
  } else if (const auto* save_end = std::get_if<SaveTransferEnd>(&message)) {
    handle_save_end(*save_end);
  } else if (const auto* ping = std::get_if<HeartbeatPing>(&message)) {
    HeartbeatPong pong;
    pong.ping_id = ping->ping_id;
    pong.echo_sender_time_ms = ping->sender_time_ms;
    pong.completed_tick = next_tick_ > 0 ? next_tick_ - 1 : 0;
    (void)send_msg(Channel::Control, DeliveryMode::ReliableOrdered, pong);
  } else if (const auto* pong = std::get_if<HeartbeatPong>(&message)) {
    if (now_ms >= pong->echo_sender_time_ms) {
      last_rtt_ms_ = static_cast<std::uint32_t>(
          std::min<TimeMs>(now_ms - pong->echo_sender_time_ms, 0xFFFFFFFFULL));
    }
  } else if (const auto* disc = std::get_if<Disconnect>(&message)) {
    transition_disconnected(disc->reason, disc->message, false);
  } else {
    fail_protocol("unexpected message from host");
  }
}

void LockstepClient::handle_hello_accept(const HelloAccept& msg) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloAccept");
    return;
  }
  client_id_ = msg.client_id;
  assigned_company_id_ = msg.assigned_company_id;
  nonce_ = msg.world_session_nonce;
  lua_seed_ = msg.lua_seed;
  input_delay_ticks_ = msg.input_delay_ticks;
  checksum_interval_ticks_ = msg.checksum_interval_ticks;
  sim_speed_ = msg.sim_speed;
  paused_ = msg.paused;
  expected_save_sha256_ = msg.save_sha256;
  next_tick_ = msg.start_tick;
  granted_end_ = msg.start_tick;
  peers_ = msg.peers;
  state_ = msg.need_save_transfer ? ClientState::AwaitingSaveTransfer : ClientState::LoadingSave;

  events_.emplace_back(ClientHandshakeAccepted{
      .client_id = client_id_,
      .company_id = assigned_company_id_,
      .world_session_nonce = nonce_,
      .lua_seed = lua_seed_,
      .start_tick = msg.start_tick,
      .expected_save_sha256 = expected_save_sha256_,
      .need_save_transfer = msg.need_save_transfer,
  });
}

void LockstepClient::handle_hello_reject(const PacketHeader& header, const HelloReject& msg) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloReject");
    return;
  }
  const RejectReason effective =
      header.proto_ver != kProtocolVersion ? RejectReason::ProtoMismatch : msg.reason;
  state_ = ClientState::Rejected;
  events_.emplace_back(ClientHandshakeRejected{
      .reason = effective,
      .host_proto_ver = msg.host_proto_ver,
      .message = msg.message,
  });
  transport_.disconnect(host_peer_, static_cast<std::uint16_t>(effective));
}

void LockstepClient::handle_session_start(const SessionStart& msg) {
  if (state_ != ClientState::WaitingStart) {
    fail_protocol("unexpected SessionStart");
    return;
  }
  if (msg.world_session_nonce != nonce_) {
    fail_protocol("wrong nonce in SessionStart");
    return;
  }
  next_tick_ = msg.start_tick;
  granted_end_ = msg.start_tick;
  paused_ = msg.paused;
  sim_speed_ = msg.sim_speed;
  bundles_.clear();
  state_ = ClientState::Running;
  events_.emplace_back(ClientSessionStarted{
      .start_tick = msg.start_tick,
      .paused = paused_,
      .sim_speed = sim_speed_,
  });
}

void LockstepClient::handle_tick_bundle(TickBundle bundle) {
  if (state_ != ClientState::Running) {
    fail_protocol("TickBundle outside Running state");
    return;
  }
  if (bundle.world_session_nonce != nonce_) {
    fail_protocol("wrong nonce in TickBundle");
    return;
  }
  if (bundle.target_tick != granted_end_) {
    fail_protocol("non-contiguous TickBundle");
    return;
  }
  if (bundle.granted_tick - next_tick_ >= cfg_.max_buffered_ticks) {
    fail_protocol("TickBundle exceeds buffer limit");
    return;
  }
  granted_end_ = bundle.granted_tick + 1;
  bundles_.push_back(std::move(bundle));
}

void LockstepClient::handle_save_start(const SaveTransferStart& msg) {
  if (state_ != ClientState::AwaitingSaveTransfer) {
    fail_protocol("unexpected SaveTransferStart");
    return;
  }
  if (msg.new_world_session_nonce != nonce_) {
    fail_protocol("wrong nonce in SaveTransferStart");
    return;
  }
  transfer_ = IncomingTransfer{};
  transfer_.transfer_id = msg.transfer_id;
  transfer_.total_bytes = msg.total_bytes;
  transfer_.expected_save_sha256 = msg.save_sha256;
  transfer_.active = true;
}

void LockstepClient::handle_save_chunk(const SaveTransferChunk& msg) {
  if (state_ != ClientState::AwaitingSaveTransfer || !transfer_.active ||
      msg.transfer_id != transfer_.transfer_id) {
    fail_protocol("unexpected SaveTransferChunk");
    return;
  }
  if (msg.byte_offset != transfer_.buffer.size()) {
    fail_protocol("out of order SaveTransferChunk");
    return;
  }
  if (msg.byte_offset + msg.data.size() > transfer_.total_bytes) {
    fail_protocol("SaveTransferChunk exceeds total_bytes");
    return;
  }
  transfer_.buffer.insert(transfer_.buffer.end(), msg.data.begin(), msg.data.end());
}

void LockstepClient::handle_save_end(const SaveTransferEnd& msg) {
  if (state_ != ClientState::AwaitingSaveTransfer || !transfer_.active ||
      msg.transfer_id != transfer_.transfer_id) {
    fail_protocol("unexpected SaveTransferEnd");
    return;
  }
  if (transfer_.buffer.size() != transfer_.total_bytes) {
    fail_protocol("truncated save transfer");
    return;
  }
  expected_save_sha256_ = transfer_.expected_save_sha256;
  state_ = ClientState::LoadingSave;
  events_.emplace_back(ClientSaveTransferComplete{
      .transfer_id = transfer_.transfer_id,
      .expected_save_sha256 = transfer_.expected_save_sha256,
      .data = std::move(transfer_.buffer),
  });
  transfer_ = IncomingTransfer{};
}

Result<void> LockstepClient::notify_save_loaded(const Hash256& loaded_save_sha256, bool ok) {
  if (state_ != ClientState::LoadingSave) {
    return fail(Errc::OutOfOrder);
  }
  JoinReady ready;
  ready.world_session_nonce = nonce_;
  ready.loaded_save_sha256 = loaded_save_sha256;
  ready.ok = ok;
  if (const auto res = send_msg(Channel::Control, DeliveryMode::ReliableOrdered, ready); !res) {
    return fail(res.error());
  }
  state_ = ok ? ClientState::WaitingStart : ClientState::Disconnected;
  return {};
}

Result<std::uint64_t> LockstepClient::submit_command(CompanyId acting_company_id,
                                                     OpaqueCommand command) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > kMaxOpaqueCmdBytes) {
    return fail(Errc::TooLarge);
  }
  const std::uint64_t seq = next_client_seq_++;
  CmdSubmit msg;
  msg.world_session_nonce = nonce_;
  msg.client_seq = seq;
  msg.acting_company_id = acting_company_id;
  msg.command = std::move(command);
  if (const auto res = send_msg(Channel::Lockstep, DeliveryMode::ReliableOrdered, msg); !res) {
    return fail(res.error());
  }
  return seq;
}

Result<std::uint64_t> LockstepClient::request_pause(bool paused) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  const std::uint64_t seq = next_client_seq_++;
  SimControlReq req;
  req.world_session_nonce = nonce_;
  req.client_seq = seq;
  req.action = SimControlAction::SetPause;
  req.value = paused ? 1 : 0;
  if (const auto res = send_msg(Channel::Control, DeliveryMode::ReliableOrdered, req); !res) {
    return fail(res.error());
  }
  return seq;
}

Result<std::uint64_t> LockstepClient::request_speed(std::uint8_t speed) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (!is_valid_sim_speed(speed)) {
    return fail(Errc::BadValue);
  }
  const std::uint64_t seq = next_client_seq_++;
  SimControlReq req;
  req.world_session_nonce = nonce_;
  req.client_seq = seq;
  req.action = SimControlAction::SetSpeed;
  req.value = speed;
  if (const auto res = send_msg(Channel::Control, DeliveryMode::ReliableOrdered, req); !res) {
    return fail(res.error());
  }
  return seq;
}

Result<TickBundle> LockstepClient::consume_next_tick() {
  if (state_ != ClientState::Running || !can_execute_next_tick() || bundles_.empty()) {
    return fail(Errc::OutOfOrder);
  }

  TickBundle out;
  TickBundle& front = bundles_.front();
  if (front.target_tick == next_tick_) {
    out.world_session_nonce = front.world_session_nonce;
    out.target_tick = next_tick_;
    out.granted_tick = next_tick_;
    out.paused = front.paused;
    out.sim_speed = front.sim_speed;
    out.cmds = std::move(front.cmds);
  } else {
    out.world_session_nonce = front.world_session_nonce;
    out.target_tick = next_tick_;
    out.granted_tick = next_tick_;
    out.paused = front.paused;
    out.sim_speed = front.sim_speed;
  }

  paused_ = out.paused;
  sim_speed_ = out.sim_speed;

  const Tick completed = next_tick_;
  ++next_tick_;
  if (next_tick_ > front.granted_tick) {
    bundles_.pop_front();
  }

  TickAck ack;
  ack.world_session_nonce = nonce_;
  ack.completed_tick = completed;
  if (const auto res = send_msg(Channel::Lockstep, DeliveryMode::ReliableOrdered, ack); !res) {
    return fail(res.error());
  }
  return out;
}

Result<void> LockstepClient::submit_checksum(Tick tick, std::uint64_t combined_hash,
                                             std::vector<ChecksumComponent> components) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  auto norm = normalize_components(std::move(components));
  if (!norm) {
    return fail(norm.error());
  }
  StateChecksum msg;
  msg.world_session_nonce = nonce_;
  msg.tick = tick;
  msg.combined_hash = combined_hash;
  msg.components = std::move(*norm);
  return send_msg(Channel::Lockstep, DeliveryMode::ReliableOrdered, msg);
}

void LockstepClient::disconnect(DisconnectReason reason, std::string_view message) {
  if (state_ == ClientState::Idle || state_ == ClientState::Disconnected ||
      state_ == ClientState::Rejected) {
    return;
  }
  Disconnect disc;
  disc.reason = reason;
  disc.message = std::string(message);
  (void)send_msg(Channel::Control, DeliveryMode::ReliableOrdered, disc);
  transition_disconnected(reason, message, true);
}

std::vector<ClientEvent> LockstepClient::take_events() {
  std::vector<ClientEvent> out;
  out.swap(events_);
  return out;
}

void LockstepClient::fail_protocol(std::string_view message) {
  Disconnect disc;
  disc.reason = DisconnectReason::ProtoError;
  disc.message = std::string(message);
  (void)send_msg(Channel::Control, DeliveryMode::ReliableOrdered, disc);
  transition_disconnected(DisconnectReason::ProtoError, message, true);
}

void LockstepClient::transition_disconnected(DisconnectReason reason, std::string_view message,
                                             bool notify_transport) {
  state_ = ClientState::Disconnected;
  bundles_.clear();
  if (notify_transport && host_peer_ != kInvalidPeer) {
    transport_.disconnect(host_peer_, static_cast<std::uint16_t>(reason));
  }
  events_.emplace_back(ClientDisconnected{.reason = reason, .message = std::string(message)});
}

Result<void> LockstepClient::send_msg(Channel channel, DeliveryMode mode, const Message& msg) {
  const auto encoded = encode_packet(msg);
  if (!encoded) {
    return fail(encoded.error());
  }
  return transport_.send(host_peer_, channel, mode, *encoded);
}

}  // namespace mf3::net
