#include "mf3/net/session.hpp"

#include <algorithm>
#include <utility>

namespace mf3::net {
namespace {

using mf3::core::CmdAck;
using mf3::core::CmdRejectReason;
using mf3::core::CmdSubmit;
using mf3::core::DesyncFinding;
using mf3::core::DesyncNotice;
using mf3::core::Disconnect;
using mf3::core::DisconnectReason;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::FirstFrameAction;
using mf3::core::Frame;
using mf3::core::FrameHeader;
using mf3::core::FrameLimits;
using mf3::core::HeartbeatPing;
using mf3::core::HeartbeatPong;
using mf3::core::HelloAccept;
using mf3::core::HelloReject;
using mf3::core::HelloReq;
using mf3::core::HostHandshakeConfig;
using mf3::core::JoinReady;
using mf3::core::MsgType;
using mf3::core::PeerInfo;
using mf3::core::PeerJoined;
using mf3::core::PeerLeft;
using mf3::core::Phase;
using mf3::core::RejectReason;
using mf3::core::Result;
using mf3::core::SequencerConfig;
using mf3::core::SessionStart;
using mf3::core::SimControlAction;
using mf3::core::SimControlReq;
using mf3::core::StateSum;
using mf3::core::Tick;
using mf3::core::TickBundle;
using mf3::core::TickDone;

HostConfig sanitize_host_config(HostConfig cfg) noexcept {
  cfg.max_clients = std::min<std::uint32_t>(
      cfg.max_clients, static_cast<std::uint32_t>(mf3::core::kMaxPeersInHello));
  cfg.max_cmd_data_bytes = std::min(cfg.max_cmd_data_bytes, mf3::core::kMaxCmdData);
  cfg.max_cmd_bytes_per_tick = std::min<std::uint32_t>(
      cfg.max_cmd_bytes_per_tick, static_cast<std::uint32_t>(mf3::core::kMaxBundleCmdBytes));
  return cfg;
}

SequencerConfig make_sequencer_config(const HostConfig& cfg) noexcept {
  SequencerConfig sc;
  sc.input_delay_ticks = cfg.input_delay_ticks;
  sc.max_cmd_bytes_per_tick = cfg.max_cmd_bytes_per_tick;
  sc.max_cmd_bytes = cfg.max_cmd_data_bytes;
  sc.initial_paused = cfg.initial_paused;
  sc.initial_sim_speed = cfg.initial_sim_speed;
  return sc;
}

std::uint32_t make_desync_window(const HostConfig& cfg) noexcept {
  const std::uint64_t scaled = static_cast<std::uint64_t>(cfg.state_sum_interval_ticks) * 8ULL;
  return static_cast<std::uint32_t>(std::max<std::uint64_t>(64ULL, scaled));
}

}  // namespace

Result<void> validate_host_config(const HostConfig& config) noexcept {
  if (config.max_clients > mf3::core::kMaxPeersInHello) {
    return fail(Errc::TooLarge);
  }
  if (config.max_cmd_data_bytes > mf3::core::kMaxCmdData) {
    return fail(Errc::TooLarge);
  }
  if (config.max_cmd_bytes_per_tick > mf3::core::kMaxBundleCmdBytes) {
    return fail(Errc::TooLarge);
  }
  if (!mf3::core::is_valid_sim_speed(config.initial_sim_speed)) {
    return fail(Errc::BadValue);
  }
  return {};
}

// ---- LockstepHost ----------------------------------------------------------

LockstepHost::LockstepHost(HostConfig config)
    : cfg_(sanitize_host_config(config)),
      sequencer_(cfg_.world_session_nonce, cfg_.start_tick, make_sequencer_config(cfg_)),
      pacer_(cfg_.world_session_nonce, cfg_.max_lead_ticks),
      desync_(cfg_.world_session_nonce, make_desync_window(cfg_)) {}

HostHandshakeConfig LockstepHost::handshake_config() const noexcept {
  HostHandshakeConfig hc;
  hc.game_build = cfg_.game_build;
  hc.hook_set_sha256 = cfg_.hook_set_sha256;
  hc.mod_set_sha256 = cfg_.mod_set_sha256;
  hc.save_sha256 = cfg_.save_sha256;
  hc.max_clients = cfg_.max_clients;
  hc.fail_closed = cfg_.fail_closed;
  hc.session_in_progress = sequencer_.next_tick() > cfg_.start_tick;
  return hc;
}

Result<ConnectionId> LockstepHost::accept_connection(std::unique_ptr<mf3::core::ITransport> stream,
                                                     TimeMs now_ms) {
  if (stream == nullptr || !stream->is_open()) {
    return fail(Errc::Closed);
  }
  if (pending_handshake_count() >= cfg_.max_pending_handshakes) {
    stream->close();
    return fail(Errc::TooLarge);
  }

  const ConnectionId conn_id = next_conn_id_++;
  auto [it, inserted] = peers_.try_emplace(conn_id, conn_id, std::move(stream));
  if (!inserted) {
    return fail(Errc::OutOfOrder);
  }
  it->second.phase = PeerPhase::AwaitingHello;
  it->second.phase_entered_ms = now_ms;
  it->second.last_activity_ms = now_ms;
  it->second.last_ping_sent_ms = now_ms;
  return conn_id;
}

void LockstepHost::poll(TimeMs now_ms) {
  std::vector<ConnectionId> ids;
  ids.reserve(peers_.size());
  for (const auto& entry : peers_) {
    ids.push_back(entry.first);
  }

  for (const ConnectionId conn_id : ids) {
    const auto it = peers_.find(conn_id);
    if (it == peers_.end()) {
      continue;
    }
    PeerSlot& slot = it->second;
    (void)slot.conn.flush(now_ms);
    const auto pump_res = slot.conn.pump_incoming();

    bool dropped = false;
    while (auto frame_res = slot.conn.poll_frame()) {
      if (!frame_res->has_value()) {
        const bool send_disc = slot.phase != PeerPhase::AwaitingHello;
        drop_peer(conn_id, DisconnectReason::ProtoError, send_disc, "frame decode error", now_ms);
        dropped = true;
        break;
      }
      process_peer_frame(slot, **frame_res, now_ms, dropped);
      if (dropped) {
        break;
      }
    }

    if (!dropped && !pump_res) {
      drop_peer(conn_id, DisconnectReason::Normal, false, "transport closed", now_ms);
    }
  }

  check_timeouts_and_heartbeats(now_ms);
  pump_draining(now_ms);
}

void LockstepHost::process_peer_frame(PeerSlot& slot, const Frame& frame, TimeMs now_ms,
                                      bool& dropped) {
  if (slot.phase == PeerPhase::AwaitingHello) {
    const FirstFrameAction action = mf3::core::classify_first_frame(frame.header);
    if (action == FirstFrameAction::Close) {
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, false, "expected HelloReq", now_ms);
      dropped = true;
      return;
    }
    if (action == FirstFrameAction::RejectProtoMismatch) {
      reject_peer(slot.conn_id, RejectReason::ProtoMismatch, "protocol version mismatch", now_ms);
      dropped = true;
      return;
    }
    const auto req = HelloReq::decode(frame.payload);
    if (!req) {
      reject_peer(slot.conn_id, RejectReason::BadHandshake, "malformed HelloReq", now_ms);
      dropped = true;
      return;
    }
    slot.last_activity_ms = now_ms;
    handle_hello(slot, *req, now_ms, dropped);
    return;
  }

  slot.last_activity_ms = now_ms;
  switch (frame.header.msg_type) {
    case MsgType::JoinReady: {
      const auto msg = JoinReady::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad JoinReady", now_ms);
        dropped = true;
        return;
      }
      handle_join_ready(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::CmdSubmit: {
      const auto msg = CmdSubmit::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad CmdSubmit", now_ms);
        dropped = true;
        return;
      }
      handle_cmd_submit(slot, *msg);
      return;
    }
    case MsgType::SimControlReq: {
      const auto msg = SimControlReq::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad SimControlReq", now_ms);
        dropped = true;
        return;
      }
      handle_sim_control_req(slot, *msg);
      return;
    }
    case MsgType::TickDone: {
      const auto msg = TickDone::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad TickDone", now_ms);
        dropped = true;
        return;
      }
      handle_tick_done(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::StateSum: {
      const auto msg = StateSum::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad StateSum", now_ms);
        dropped = true;
        return;
      }
      handle_state_sum(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::HeartbeatPing: {
      const auto msg = HeartbeatPing::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad HeartbeatPing", now_ms);
        dropped = true;
        return;
      }
      handle_heartbeat_ping(slot, *msg);
      return;
    }
    case MsgType::HeartbeatPong: {
      const auto msg = HeartbeatPong::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "bad HeartbeatPong", now_ms);
        dropped = true;
        return;
      }
      handle_heartbeat_pong(slot, *msg, now_ms);
      return;
    }
    case MsgType::Disconnect: {
      const auto msg = Disconnect::decode(frame.payload);
      if (!msg) {
        drop_peer(slot.conn_id, DisconnectReason::ProtoError, false, "bad Disconnect", now_ms);
        dropped = true;
        return;
      }
      handle_disconnect_msg(slot, *msg, now_ms, dropped);
      return;
    }
    case MsgType::HelloReq:
    case MsgType::HelloAccept:
    case MsgType::HelloReject:
    case MsgType::PeerJoined:
    case MsgType::PeerLeft:
    case MsgType::SessionStart:
    case MsgType::CmdAck:
    case MsgType::TickBundle:
    case MsgType::DesyncNotice:
    case MsgType::ResyncStart:
    case MsgType::ResyncChunk:
    case MsgType::ResyncEnd:
    case MsgType::ResyncReady:
    case MsgType::ResyncAbort:
      drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected client message",
                now_ms);
      dropped = true;
      return;
  }
}

void LockstepHost::handle_hello(PeerSlot& slot, const HelloReq& req, TimeMs now_ms, bool& dropped) {
  const auto reject_reason = mf3::core::check_hello(
      req, handshake_config(), static_cast<std::uint32_t>(client_to_conn_.size()));
  if (reject_reason.has_value()) {
    reject_peer(slot.conn_id, *reject_reason, "handshake rejected", now_ms);
    dropped = true;
    return;
  }

  const mf3::core::ClientId cid = next_client_id_++;
  const std::vector<PeerInfo> existing = active_peers();

  slot.client_id = cid;
  slot.company_id = cfg_.default_company_id;
  slot.player_name = req.player_name;
  slot.phase = PeerPhase::AwaitingReady;
  slot.phase_entered_ms = now_ms;
  slot.last_activity_ms = now_ms;
  slot.last_ping_sent_ms = now_ms;
  slot.conn.set_phase(Phase::Established);
  client_to_conn_[cid] = slot.conn_id;

  HelloAccept accept;
  accept.client_id = cid;
  accept.assigned_company_id = slot.company_id;
  accept.world_session_nonce = sequencer_.nonce();
  accept.lua_seed = cfg_.lua_seed;
  accept.state_sum_interval_ticks = cfg_.state_sum_interval_ticks;
  accept.tick_rate_hz = cfg_.tick_rate_hz;
  accept.save_sha256 = cfg_.save_sha256;
  accept.start_tick = sequencer_.next_tick();
  accept.input_delay_ticks = cfg_.input_delay_ticks;
  accept.paused = sequencer_.paused();
  accept.sim_speed = sequencer_.sim_speed();
  accept.peers = existing;
  (void)slot.conn.send_message(Priority::Control, accept, FrameLimits{}.pre_handshake_max_payload);
  (void)slot.conn.flush(now_ms);

  events_.emplace_back(HostClientAccepted{
      .client_id = cid,
      .connection = slot.conn_id,
      .player_name = slot.player_name,
  });
}

void LockstepHost::handle_join_ready(PeerSlot& slot, const JoinReady& msg, TimeMs now_ms,
                                     bool& dropped) {
  if (slot.phase != PeerPhase::AwaitingReady) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "unexpected JoinReady", now_ms);
    dropped = true;
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "wrong nonce in JoinReady", now_ms);
    dropped = true;
    return;
  }
  if (sequencer_.next_tick() > cfg_.start_tick) {
    drop_peer(slot.conn_id, DisconnectReason::ResyncFailed, true, "session already in progress",
              now_ms);
    dropped = true;
    return;
  }
  if (!msg.ok || msg.loaded_save_sha256 != cfg_.save_sha256) {
    drop_peer(slot.conn_id, DisconnectReason::ResyncFailed, true, "save verification failed",
              now_ms);
    dropped = true;
    return;
  }

  const Tick join_tick = sequencer_.next_tick();
  slot.phase = PeerPhase::Running;
  slot.phase_entered_ms = now_ms;
  pacer_.add_client(slot.client_id, join_tick);

  SessionStart start;
  start.world_session_nonce = sequencer_.nonce();
  start.start_tick = join_tick;
  start.paused = sequencer_.paused();
  start.sim_speed = sequencer_.sim_speed();
  (void)slot.conn.send_message(Priority::Control, start);
  (void)slot.conn.flush();

  PeerJoined joined;
  joined.peer = PeerInfo{
      .client_id = slot.client_id,
      .company_id = slot.company_id,
      .player_name = slot.player_name,
  };
  joined.join_tick = join_tick;

  const auto encoded = mf3::core::encode_message(joined);
  if (encoded) {
    for (auto& entry : peers_) {
      if (entry.second.phase == PeerPhase::Running && entry.first != slot.conn_id) {
        (void)entry.second.conn.enqueue_frame(Priority::Control, *encoded);
        (void)entry.second.conn.flush();
      }
    }
  }

  events_.emplace_back(HostClientReady{.client_id = slot.client_id, .join_tick = join_tick});
}

void LockstepHost::handle_cmd_submit(PeerSlot& slot, const CmdSubmit& msg) {
  const auto send_ack = [&](const CmdAck& ack) {
    (void)slot.conn.send_message(Priority::Lockstep, ack);
    (void)slot.conn.flush();
  };
  const auto reject_ack = [&](CmdRejectReason reason) {
    send_ack(CmdAck{
        .client_seq = msg.client_seq,
        .accepted = false,
        .reject_reason = reason,
        .scheduled_tick = 0,
    });
  };

  if (slot.phase != PeerPhase::Running) {
    reject_ack(CmdRejectReason::NotReady);
    return;
  }
  if (desync_detected_) {
    reject_ack(CmdRejectReason::DesyncHalted);
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    reject_ack(CmdRejectReason::InvalidNonce);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    reject_ack(CmdRejectReason::OutOfOrderSeq);
    return;
  }

  // TODO(B3 / Phase 4): verify msg.acting_company_id against slot.company_id
  // and reject with CmdRejectReason::OwnershipDenied when Separate Companies lands.
  const CmdAck ack = sequencer_.submit(slot.client_id, msg);
  if (ack.accepted) {
    // Advance last_client_seq strictly after all validations and queueing succeed.
    slot.last_client_seq = msg.client_seq;
  }
  send_ack(ack);
}

void LockstepHost::handle_sim_control_req(PeerSlot& slot, const SimControlReq& msg) {
  const auto send_ack = [&](const CmdAck& ack) {
    (void)slot.conn.send_message(Priority::Control, ack);
    (void)slot.conn.flush();
  };
  const auto reject_ack = [&](CmdRejectReason reason) {
    send_ack(CmdAck{
        .client_seq = msg.client_seq,
        .accepted = false,
        .reject_reason = reason,
        .scheduled_tick = 0,
    });
  };

  if (slot.phase != PeerPhase::Running) {
    reject_ack(CmdRejectReason::NotReady);
    return;
  }
  if (desync_detected_) {
    reject_ack(CmdRejectReason::DesyncHalted);
    return;
  }
  if (msg.world_session_nonce != sequencer_.nonce()) {
    reject_ack(CmdRejectReason::InvalidNonce);
    return;
  }
  if (msg.client_seq == 0 || msg.client_seq <= slot.last_client_seq) {
    reject_ack(CmdRejectReason::OutOfOrderSeq);
    return;
  }

  const bool allowed = (cfg_.sim_control_policy == SimControlPolicy::Anyone) ||
                       (cfg_.sim_control_policy == SimControlPolicy::AnyCanPause &&
                        msg.action == SimControlAction::SetPause);
  if (!allowed) {
    reject_ack(CmdRejectReason::PermissionDenied);
    return;
  }

  const Result<Tick> scheduled = msg.action == SimControlAction::SetPause
                                     ? sequencer_.schedule_pause(msg.value == 1)
                                     : sequencer_.schedule_speed(msg.value);
  if (!scheduled) {
    reject_ack(CmdRejectReason::ResyncInProgress);
    return;
  }

  // Advance last_client_seq only after policy and scheduler validation succeed.
  slot.last_client_seq = msg.client_seq;
  send_ack(CmdAck{
      .client_seq = msg.client_seq,
      .accepted = true,
      .reject_reason = CmdRejectReason::None,
      .scheduled_tick = *scheduled,
  });
}

void LockstepHost::handle_tick_done(PeerSlot& slot, const TickDone& msg, TimeMs now_ms,
                                    bool& dropped) {
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "TickDone before Running", now_ms);
    dropped = true;
    return;
  }
  if (msg.completed_tick >= sequencer_.next_tick()) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "TickDone ahead of host", now_ms);
    dropped = true;
    return;
  }
  if (!pacer_.on_tick_done(slot.client_id, msg)) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "invalid TickDone", now_ms);
    dropped = true;
  }
}

void LockstepHost::handle_state_sum(PeerSlot& slot, const StateSum& msg, TimeMs now_ms,
                                    bool& dropped) {
  if (slot.phase != PeerPhase::Running) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "StateSum before Running", now_ms);
    dropped = true;
    return;
  }
  const auto findings = desync_.record_client(slot.client_id, msg);
  if (!findings) {
    drop_peer(slot.conn_id, DisconnectReason::ProtoError, true, "invalid StateSum", now_ms);
    dropped = true;
    return;
  }
  report_desync_findings(*findings);
}

void LockstepHost::handle_heartbeat_ping(PeerSlot& slot, const HeartbeatPing& msg) {
  HeartbeatPong pong;
  pong.echo_timestamp_us = msg.timestamp_us;
  pong.completed_tick =
      sequencer_.next_tick() > cfg_.start_tick ? sequencer_.next_tick() - 1 : cfg_.start_tick;
  (void)slot.conn.send_message(Priority::Control, pong);
  (void)slot.conn.flush();
}

void LockstepHost::handle_heartbeat_pong(PeerSlot& slot, const HeartbeatPong& msg, TimeMs now_ms) {
  const std::uint64_t now_us = now_ms * 1000ULL;
  if (now_us >= msg.echo_timestamp_us) {
    const std::uint64_t rtt_ms = (now_us - msg.echo_timestamp_us) / 1000ULL;
    slot.last_rtt_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(rtt_ms, 0xFFFFFFFFULL));
  }
}

void LockstepHost::handle_disconnect_msg(PeerSlot& slot, const Disconnect& msg, TimeMs now_ms,
                                         bool& dropped) {
  drop_peer(slot.conn_id, msg.reason, false, msg.message, now_ms);
  dropped = true;
}

Result<Tick> LockstepHost::submit_local_command(mf3::core::CompanyId acting_company_id,
                                                OpaqueCommand command) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > std::min(cfg_.max_cmd_data_bytes, mf3::core::kMaxCmdData)) {
    return fail(Errc::TooLarge);
  }

  CmdSubmit sub;
  sub.world_session_nonce = sequencer_.nonce();
  sub.client_seq = ++host_seq_;
  sub.acting_company_id = acting_company_id;
  sub.cmd_kind = command.cmd_kind;
  sub.bbox = command.bbox;
  sub.cmd_data = std::move(command.payload);

  const CmdAck ack = sequencer_.submit(kHostClientId, sub);
  if (!ack.accepted) {
    const bool size_or_queue = ack.reject_reason == CmdRejectReason::QueueFull ||
                               ack.reject_reason == CmdRejectReason::PayloadTooLarge;
    return fail(size_or_queue ? Errc::TooLarge : Errc::BadValue);
  }
  return ack.scheduled_tick;
}

Result<Tick> LockstepHost::set_pause(bool paused) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  return sequencer_.schedule_pause(paused);
}

Result<Tick> LockstepHost::set_speed(std::uint8_t speed) {
  if (desync_detected_) {
    return fail(Errc::OutOfOrder);
  }
  return sequencer_.schedule_speed(speed);
}

bool LockstepHost::can_advance_tick() const noexcept {
  return !desync_detected_ && pacer_.can_emit(sequencer_.next_tick());
}

Result<TickBundle> LockstepHost::advance_tick() {
  if (!can_advance_tick()) {
    return fail(Errc::OutOfOrder);
  }
  const bool prev_paused = sequencer_.paused();
  const std::uint8_t prev_speed = sequencer_.sim_speed();

  TickBundle bundle = sequencer_.emit_next();
  if (bundle.paused != prev_paused || bundle.sim_speed != prev_speed) {
    events_.emplace_back(HostSimControlChanged{
        .effective_tick = bundle.target_tick,
        .paused = bundle.paused,
        .sim_speed = bundle.sim_speed,
    });
  }

  broadcast_running(Priority::Lockstep, bundle);
  return bundle;
}

Result<void> LockstepHost::record_local_state_sum(Tick tick,
                                                  std::vector<mf3::core::SumEntry> sums) {
  StateSum msg;
  msg.world_session_nonce = sequencer_.nonce();
  msg.tick = tick;
  msg.sums = std::move(sums);
  const auto findings = desync_.record_host(msg);
  if (!findings) {
    return fail(findings.error());
  }
  report_desync_findings(*findings);
  return {};
}

Result<void> LockstepHost::kick(mf3::core::ClientId client_id, DisconnectReason reason,
                                std::string_view message, std::optional<TimeMs> now_ms) {
  const auto map_it = client_to_conn_.find(client_id);
  if (map_it == client_to_conn_.end()) {
    return fail(Errc::UnknownClient);
  }
  drop_peer(map_it->second, reason, true, message, now_ms);
  return {};
}

void LockstepHost::shutdown(std::string_view message, std::optional<TimeMs> now_ms) {
  std::vector<ConnectionId> ids;
  ids.reserve(peers_.size());
  for (const auto& entry : peers_) {
    ids.push_back(entry.first);
  }
  for (const ConnectionId conn_id : ids) {
    if (peers_.contains(conn_id)) {
      drop_peer(conn_id, DisconnectReason::HostShutdown, true, message, now_ms);
    }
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

std::size_t LockstepHost::pending_handshake_count() const noexcept {
  std::size_t count = 0;
  for (const auto& entry : peers_) {
    if (entry.second.phase == PeerPhase::AwaitingHello) {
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

std::vector<HostEvent> LockstepHost::take_events() {
  std::vector<HostEvent> out;
  out.swap(events_);
  return out;
}

void LockstepHost::report_desync_findings(const std::vector<DesyncFinding>& findings) {
  if (findings.empty()) {
    return;
  }
  desync_detected_ = true;
  for (const DesyncFinding& f : findings) {
    DesyncNotice notice;
    notice.world_session_nonce = sequencer_.nonce();
    notice.tick = f.tick;
    notice.sum_id = f.sum_id;
    broadcast_running(Priority::Control, notice);

    events_.emplace_back(HostDesyncDetected{
        .tick = f.tick,
        .client_id = f.client,
        .sum_id = f.sum_id,
    });
  }
}

void LockstepHost::reject_peer(ConnectionId conn_id, RejectReason reason, std::string_view text,
                               TimeMs now_ms) {
  const auto it = peers_.find(conn_id);
  if (it == peers_.end()) {
    return;
  }
  HelloReject rej;
  rej.reason = reason;
  rej.message = std::string(text);
  (void)it->second.conn.send_message(Priority::Control, rej,
                                     FrameLimits{}.pre_handshake_max_payload);
  it->second.conn.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);

  FramedConnection conn = std::move(it->second.conn);
  peers_.erase(it);
  events_.emplace_back(HostClientRejected{.connection = conn_id, .reason = reason});
  move_to_draining(std::move(conn), now_ms);
}

void LockstepHost::drop_peer(ConnectionId conn_id, DisconnectReason reason, bool send_disconnect,
                             std::string_view text, std::optional<TimeMs> now_ms) {
  const auto it = peers_.find(conn_id);
  if (it == peers_.end()) {
    return;
  }

  const mf3::core::ClientId cid = it->second.client_id;
  const bool was_running = it->second.phase == PeerPhase::Running;

  if (send_disconnect) {
    Disconnect disc;
    disc.reason = reason;
    disc.message = std::string(text);
    (void)it->second.conn.send_message(Priority::Control, disc);
    it->second.conn.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);
  } else {
    it->second.conn.close_immediately();
  }

  FramedConnection conn = std::move(it->second.conn);
  peers_.erase(it);
  if (cid != 0) {
    client_to_conn_.erase(cid);
    pacer_.remove_client(cid);
    events_.emplace_back(HostClientDisconnected{.client_id = cid, .reason = reason});
  }
  if (was_running) {
    PeerLeft left;
    left.client_id = cid;
    left.reason = reason;
    left.leave_tick = sequencer_.next_tick();
    broadcast_running(Priority::Control, left);
    if (cfg_.pause_on_client_disconnect && !sequencer_.paused()) {
      (void)sequencer_.schedule_pause(true);
    }
  }

  move_to_draining(std::move(conn), now_ms);
}

void LockstepHost::move_to_draining(FramedConnection conn, std::optional<TimeMs> now_ms) {
  if (conn.is_open()) {
    draining_.push_back(DrainingSlot{.conn = std::move(conn), .started_ms = now_ms});
  }
}

void LockstepHost::pump_draining(TimeMs now_ms) {
  for (auto& slot : draining_) {
    if (!slot.started_ms.has_value()) {
      slot.started_ms = now_ms;
    }
    (void)slot.conn.flush(now_ms);
    const TimeMs started = *slot.started_ms;
    if (slot.conn.is_open() && now_ms >= started && now_ms - started >= cfg_.drain_timeout_ms) {
      slot.conn.close_immediately();
    }
  }
  std::erase_if(draining_, [](const DrainingSlot& s) { return !s.conn.is_open(); });
}

void LockstepHost::check_timeouts_and_heartbeats(TimeMs now_ms) {
  struct TimedOut {
    ConnectionId id = kInvalidConnection;
    bool send_disconnect = false;
  };
  std::vector<TimedOut> expired;

  for (auto& entry : peers_) {
    PeerSlot& slot = entry.second;
    if (slot.phase == PeerPhase::AwaitingHello) {
      if (now_ms >= slot.phase_entered_ms &&
          now_ms - slot.phase_entered_ms >= cfg_.handshake_timeout_ms) {
        expired.push_back(TimedOut{.id = entry.first, .send_disconnect = false});
      }
      continue;
    }

    if (slot.phase == PeerPhase::AwaitingReady) {
      // Loading a shared save from disk can take much longer than running idle timeout.
      if (now_ms >= slot.phase_entered_ms &&
          now_ms - slot.phase_entered_ms >= cfg_.loading_timeout_ms) {
        expired.push_back(TimedOut{.id = entry.first, .send_disconnect = true});
      }
      continue;
    }

    if (now_ms >= slot.last_activity_ms && now_ms - slot.last_activity_ms >= cfg_.idle_timeout_ms) {
      expired.push_back(TimedOut{.id = entry.first, .send_disconnect = true});
      continue;
    }

    if (cfg_.heartbeat_interval_ms != 0 && now_ms >= slot.last_ping_sent_ms &&
        now_ms - slot.last_ping_sent_ms >= cfg_.heartbeat_interval_ms) {
      slot.last_ping_sent_ms = now_ms;
      HeartbeatPing ping;
      ping.timestamp_us = now_ms * 1000ULL;
      (void)slot.conn.send_message(Priority::Control, ping);
      (void)slot.conn.flush();
    }
  }

  for (const TimedOut& item : expired) {
    drop_peer(item.id, DisconnectReason::Timeout, item.send_disconnect, "connection timed out",
              now_ms);
  }
}

// ---- LockstepClient --------------------------------------------------------

LockstepClient::LockstepClient(std::unique_ptr<mf3::core::ITransport> transport,
                               ClientConfig config)
    : conn_(std::move(transport)),
      cfg_(std::move(config)),
      barrier_(0, 0, cfg_.max_buffered_ticks) {}

Result<void> LockstepClient::start(TimeMs now_ms) {
  if (state_ != ClientState::Idle) {
    return fail(Errc::OutOfOrder);
  }
  if (!conn_.is_open()) {
    return fail(Errc::Closed);
  }

  phase_entered_ms_ = now_ms;
  last_activity_ms_ = now_ms;
  last_ping_sent_ms_ = now_ms;

  HelloReq req;
  req.game_build = cfg_.game_build;
  req.mf3_version = cfg_.mf3_version;
  req.hook_set_sha256 = cfg_.hook_set_sha256;
  req.mod_set_sha256 = cfg_.mod_set_sha256;
  req.save_sha256 = cfg_.save_sha256;
  req.player_name = cfg_.player_name;
  req.client_caps = cfg_.client_caps;

  if (const auto res =
          conn_.send_message(Priority::Control, req, FrameLimits{}.pre_handshake_max_payload);
      !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  state_ = ClientState::HandshakeSent;
  return {};
}

void LockstepClient::poll(TimeMs now_ms) {
  // Always flush pending frames and advance graceful EOF drain (even after
  // transitioning to Disconnected, e.g. Disconnect or JoinReady(false)).
  (void)conn_.flush(now_ms);

  if (state_ == ClientState::Idle || state_ == ClientState::Disconnected ||
      state_ == ClientState::Rejected) {
    return;
  }

  const auto pump_res = conn_.pump_incoming();
  while (auto frame_res = conn_.poll_frame()) {
    if (!frame_res->has_value()) {
      fail_protocol("frame decode error from host", now_ms);
      return;
    }
    handle_frame(**frame_res, now_ms);
    if (state_ == ClientState::Disconnected || state_ == ClientState::Rejected) {
      return;
    }
  }

  if (!pump_res && state_ != ClientState::Disconnected && state_ != ClientState::Rejected) {
    transition_disconnected(DisconnectReason::Normal, "connection closed by host", false, now_ms);
    return;
  }

  if (state_ == ClientState::HandshakeSent) {
    if (cfg_.idle_timeout_ms != 0 && now_ms >= last_activity_ms_ &&
        now_ms - last_activity_ms_ >= cfg_.idle_timeout_ms) {
      transition_disconnected(DisconnectReason::Timeout, "handshake timed out", true, now_ms);
    }
    return;
  }

  if (state_ == ClientState::LoadingSave || state_ == ClientState::WaitingStart) {
    if (cfg_.loading_timeout_ms != 0 && now_ms >= phase_entered_ms_ &&
        now_ms - phase_entered_ms_ >= cfg_.loading_timeout_ms) {
      transition_disconnected(DisconnectReason::Timeout, "save load timed out", true, now_ms);
    }
    return;
  }

  // Running or Desynced: enforce idle timeout and send periodic heartbeats.
  if (cfg_.idle_timeout_ms != 0 && now_ms >= last_activity_ms_ &&
      now_ms - last_activity_ms_ >= cfg_.idle_timeout_ms) {
    transition_disconnected(DisconnectReason::Timeout, "host timed out", true, now_ms);
    return;
  }

  if (cfg_.heartbeat_interval_ms != 0 && now_ms >= last_ping_sent_ms_ &&
      now_ms - last_ping_sent_ms_ >= cfg_.heartbeat_interval_ms) {
    last_ping_sent_ms_ = now_ms;
    HeartbeatPing ping;
    ping.timestamp_us = now_ms * 1000ULL;
    (void)conn_.send_message(Priority::Control, ping);
    (void)conn_.flush(now_ms);
  }
}

void LockstepClient::handle_frame(const Frame& frame, TimeMs now_ms) {
  last_activity_ms_ = now_ms;

  if (frame.header.msg_type == MsgType::HelloReject) {
    const auto rej = HelloReject::decode(frame.payload);
    if (!rej) {
      fail_protocol("malformed HelloReject", now_ms);
      return;
    }
    handle_hello_reject(frame.header, *rej, now_ms);
    return;
  }

  if (state_ == ClientState::HandshakeSent && frame.header.proto_ver != mf3::core::kProtoVersion) {
    fail_protocol("unexpected protocol version", now_ms);
    return;
  }

  switch (frame.header.msg_type) {
    case MsgType::HelloAccept: {
      const auto msg = HelloAccept::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HelloAccept", now_ms);
        return;
      }
      handle_hello_accept(*msg, now_ms);
      return;
    }
    case MsgType::SessionStart: {
      const auto msg = SessionStart::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed SessionStart", now_ms);
        return;
      }
      handle_session_start(*msg, now_ms);
      return;
    }
    case MsgType::TickBundle: {
      auto msg = TickBundle::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed TickBundle", now_ms);
        return;
      }
      handle_tick_bundle(std::move(*msg), now_ms);
      return;
    }
    case MsgType::CmdAck: {
      const auto msg = CmdAck::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed CmdAck", now_ms);
        return;
      }
      if (state_ == ClientState::Desynced) {
        return;  // ignore in-flight acks arriving after DesyncNotice
      }
      events_.emplace_back(ClientCommandAcked{
          .client_seq = msg->client_seq,
          .accepted = msg->accepted,
          .reject_reason = msg->reject_reason,
          .scheduled_tick = msg->scheduled_tick,
      });
      return;
    }
    case MsgType::PeerJoined: {
      const auto msg = PeerJoined::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed PeerJoined", now_ms);
        return;
      }
      peers_.push_back(msg->peer);
      events_.emplace_back(ClientPeerJoined{.peer = msg->peer, .join_tick = msg->join_tick});
      return;
    }
    case MsgType::PeerLeft: {
      const auto msg = PeerLeft::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed PeerLeft", now_ms);
        return;
      }
      std::erase_if(peers_, [&](const PeerInfo& p) { return p.client_id == msg->client_id; });
      events_.emplace_back(ClientPeerLeft{
          .client_id = msg->client_id,
          .reason = msg->reason,
          .leave_tick = msg->leave_tick,
      });
      return;
    }
    case MsgType::DesyncNotice: {
      const auto msg = DesyncNotice::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed DesyncNotice", now_ms);
        return;
      }
      if (msg->world_session_nonce != nonce_) {
        fail_protocol("wrong nonce in DesyncNotice", now_ms);
        return;
      }
      state_ = ClientState::Desynced;
      events_.emplace_back(ClientDesyncNoticed{.tick = msg->tick, .sum_id = msg->sum_id});
      return;
    }
    case MsgType::HeartbeatPing: {
      const auto msg = HeartbeatPing::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HeartbeatPing", now_ms);
        return;
      }
      HeartbeatPong pong;
      pong.echo_timestamp_us = msg->timestamp_us;
      pong.completed_tick = barrier_.next_tick() > 0 ? barrier_.next_tick() - 1 : 0;
      (void)conn_.send_message(Priority::Control, pong);
      (void)conn_.flush(now_ms);
      return;
    }
    case MsgType::HeartbeatPong: {
      const auto msg = HeartbeatPong::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed HeartbeatPong", now_ms);
        return;
      }
      const std::uint64_t now_us = now_ms * 1000ULL;
      if (now_us >= msg->echo_timestamp_us) {
        const std::uint64_t rtt_ms = (now_us - msg->echo_timestamp_us) / 1000ULL;
        last_rtt_ms_ = static_cast<std::uint32_t>(std::min<std::uint64_t>(rtt_ms, 0xFFFFFFFFULL));
      }
      return;
    }
    case MsgType::Disconnect: {
      const auto msg = Disconnect::decode(frame.payload);
      if (!msg) {
        fail_protocol("malformed Disconnect", now_ms);
        return;
      }
      transition_disconnected(msg->reason, msg->message, false, now_ms);
      return;
    }
    case MsgType::HelloReq:
    case MsgType::HelloReject:
    case MsgType::JoinReady:
    case MsgType::CmdSubmit:
    case MsgType::TickDone:
    case MsgType::SimControlReq:
    case MsgType::StateSum:
    case MsgType::ResyncStart:
    case MsgType::ResyncChunk:
    case MsgType::ResyncEnd:
    case MsgType::ResyncReady:
    case MsgType::ResyncAbort:
      fail_protocol("unexpected message from host", now_ms);
      return;
  }
}

void LockstepClient::handle_hello_accept(const HelloAccept& msg, TimeMs now_ms) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloAccept", now_ms);
    return;
  }
  client_id_ = msg.client_id;
  assigned_company_id_ = msg.assigned_company_id;
  nonce_ = msg.world_session_nonce;
  lua_seed_ = msg.lua_seed;
  state_sum_interval_ticks_ = msg.state_sum_interval_ticks;
  input_delay_ticks_ = msg.input_delay_ticks;
  paused_ = msg.paused;
  sim_speed_ = msg.sim_speed;
  expected_save_sha256_ = msg.save_sha256;
  peers_ = msg.peers;
  barrier_.reset(nonce_, msg.start_tick);
  conn_.set_phase(Phase::Established);
  phase_entered_ms_ = now_ms;
  state_ = ClientState::LoadingSave;

  events_.emplace_back(ClientHandshakeAccepted{
      .client_id = client_id_,
      .company_id = assigned_company_id_,
      .world_session_nonce = nonce_,
      .lua_seed = lua_seed_,
      .start_tick = msg.start_tick,
      .expected_save_sha256 = expected_save_sha256_,
  });
}

void LockstepClient::handle_hello_reject(const FrameHeader& header, const HelloReject& msg,
                                         TimeMs now_ms) {
  if (state_ != ClientState::HandshakeSent) {
    fail_protocol("unexpected HelloReject", now_ms);
    return;
  }
  const RejectReason effective = mf3::core::effective_reject_reason(header, msg);
  state_ = ClientState::Rejected;
  events_.emplace_back(ClientHandshakeRejected{
      .reason = effective,
      .host_proto_ver = header.proto_ver,
      .message = msg.message,
  });
  conn_.close_immediately();
}

void LockstepClient::handle_session_start(const SessionStart& msg, TimeMs now_ms) {
  if (state_ != ClientState::WaitingStart) {
    fail_protocol("unexpected SessionStart", now_ms);
    return;
  }
  if (msg.world_session_nonce != nonce_) {
    fail_protocol("wrong nonce in SessionStart", now_ms);
    return;
  }
  barrier_.reset(nonce_, msg.start_tick);
  paused_ = msg.paused;
  sim_speed_ = msg.sim_speed;
  phase_entered_ms_ = now_ms;
  last_activity_ms_ = now_ms;
  last_ping_sent_ms_ = now_ms;
  state_ = ClientState::Running;
  events_.emplace_back(ClientSessionStarted{
      .start_tick = msg.start_tick,
      .paused = paused_,
      .sim_speed = sim_speed_,
  });
}

void LockstepClient::handle_tick_bundle(TickBundle bundle, TimeMs now_ms) {
  if (state_ == ClientState::Desynced) {
    // DesyncNotice can arrive ahead of or interleaved with in-flight bundles
    // from the same session. Ignore stale same-nonce bundles instead of raising
    // ProtoError so the connection stays usable for a subsequent Resync*.
    if (bundle.world_session_nonce != nonce_) {
      fail_protocol("wrong nonce in TickBundle", now_ms);
    }
    return;
  }
  if (state_ != ClientState::Running) {
    fail_protocol("TickBundle outside Running state", now_ms);
    return;
  }
  if (!barrier_.on_bundle(std::move(bundle))) {
    fail_protocol("TickBarrier rejected TickBundle", now_ms);
  }
}

Result<void> LockstepClient::notify_save_loaded(const mf3::core::Hash256& loaded_save_sha256,
                                                bool ok) {
  if (state_ != ClientState::LoadingSave) {
    return fail(Errc::OutOfOrder);
  }
  JoinReady ready;
  ready.world_session_nonce = nonce_;
  ready.loaded_save_sha256 = loaded_save_sha256;
  ready.ok = ok;
  if (const auto res = conn_.send_message(Priority::Control, ready); !res) {
    return fail(res.error());
  }
  if (!ok) {
    transition_disconnected(DisconnectReason::ResyncFailed, "local save load failed", true);
    return {};
  }
  (void)conn_.flush();
  state_ = ClientState::WaitingStart;
  return {};
}

Result<std::uint64_t> LockstepClient::submit_command(mf3::core::CompanyId acting_company_id,
                                                     OpaqueCommand command) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (command.payload.size() > std::min(cfg_.max_cmd_data_bytes, mf3::core::kMaxCmdData)) {
    return fail(Errc::TooLarge);
  }
  const std::uint64_t seq = next_client_seq_++;
  CmdSubmit msg;
  msg.world_session_nonce = nonce_;
  msg.client_seq = seq;
  msg.acting_company_id = acting_company_id;
  msg.cmd_kind = command.cmd_kind;
  msg.bbox = command.bbox;
  msg.cmd_data = std::move(command.payload);

  if (const auto res = conn_.send_message(Priority::Lockstep, msg); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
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
  if (const auto res = conn_.send_message(Priority::Control, req); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return seq;
}

Result<std::uint64_t> LockstepClient::request_speed(std::uint8_t speed) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  if (!mf3::core::is_valid_sim_speed(speed)) {
    return fail(Errc::BadValue);
  }
  const std::uint64_t seq = next_client_seq_++;
  SimControlReq req;
  req.world_session_nonce = nonce_;
  req.client_seq = seq;
  req.action = SimControlAction::SetSpeed;
  req.value = speed;
  if (const auto res = conn_.send_message(Priority::Control, req); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return seq;
}

Result<TickBundle> LockstepClient::consume_next_tick() {
  if (!can_execute_next_tick()) {
    return fail(Errc::OutOfOrder);
  }

  TickBundle out;
  out.world_session_nonce = nonce_;
  out.target_tick = barrier_.next_tick();
  out.granted_tick = barrier_.next_tick();
  out.paused = barrier_.paused_for_next();
  out.sim_speed = barrier_.sim_speed_for_next();
  const auto cmds = barrier_.commands_for_next();
  out.cmds.assign(cmds.begin(), cmds.end());

  const auto done = barrier_.complete_tick();
  if (!done) {
    return fail(done.error());
  }
  paused_ = out.paused;
  sim_speed_ = out.sim_speed;

  if (const auto res = conn_.send_message(Priority::Lockstep, *done); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return out;
}

Result<void> LockstepClient::submit_state_sum(Tick tick, std::vector<mf3::core::SumEntry> sums) {
  if (state_ != ClientState::Running) {
    return fail(Errc::OutOfOrder);
  }
  StateSum msg;
  msg.world_session_nonce = nonce_;
  msg.tick = tick;
  msg.sums = std::move(sums);
  if (const auto res = conn_.send_message(Priority::Lockstep, msg); !res) {
    return fail(res.error());
  }
  (void)conn_.flush();
  return {};
}

void LockstepClient::disconnect(DisconnectReason reason, std::string_view message) {
  if (state_ == ClientState::Idle || state_ == ClientState::Disconnected ||
      state_ == ClientState::Rejected) {
    return;
  }
  Disconnect disc;
  disc.reason = reason;
  disc.message = std::string(message);
  (void)conn_.send_message(Priority::Control, disc);
  transition_disconnected(reason, message, true);
}

std::vector<ClientEvent> LockstepClient::take_events() {
  std::vector<ClientEvent> out;
  out.swap(events_);
  return out;
}

void LockstepClient::fail_protocol(std::string_view message, std::optional<TimeMs> now_ms) {
  Disconnect disc;
  disc.reason = DisconnectReason::ProtoError;
  disc.message = std::string(message);
  (void)conn_.send_message(Priority::Control, disc);
  transition_disconnected(DisconnectReason::ProtoError, message, true, now_ms);
}

void LockstepClient::transition_disconnected(DisconnectReason reason, std::string_view message,
                                             bool graceful_close, std::optional<TimeMs> now_ms) {
  state_ = ClientState::Disconnected;
  if (graceful_close) {
    conn_.close_gracefully(now_ms, cfg_.eof_drain_timeout_ms);
  } else {
    conn_.close_immediately();
  }
  events_.emplace_back(ClientDisconnected{.reason = reason, .message = std::string(message)});
}

}  // namespace mf3::net
