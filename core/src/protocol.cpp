#include "mf3/core/net/protocol.hpp"

#include <utility>

#include "mf3/core/modset/mod_sync_codec.hpp"

namespace mf3::core {
namespace {

// Completes a decode: the error from the reader, or the decoded value (moved out).
template <class T>
Result<T> done(const ByteReader& r, T& value) {
  if (auto f = r.finish(); !f) {
    return fail(f.error());
  }
  return std::move(value);
}

template <class E>
bool in_range(std::uint32_t raw, E lo, E hi) {
  return raw >= static_cast<std::uint32_t>(lo) && raw <= static_cast<std::uint32_t>(hi);
}

// A boolean encoded as one byte must be exactly 0 or 1.
bool read_bool(ByteReader& r) {
  const std::uint8_t b = r.u8();
  if (b > 1) {
    r.set_error(Errc::BadValue);
  }
  return b == 1;
}

void write_peer_info(ByteWriter& w, const PeerInfo& p) {
  w.u32(p.client_id);
  w.u32(p.company_id);
  w.string(p.player_name);
}

PeerInfo read_peer_info(ByteReader& r) {
  PeerInfo p;
  p.client_id = r.u32();
  p.company_id = r.u32();
  p.player_name = r.string(kMaxPlayerName);
  return p;
}

}  // namespace

// ---- HelloReq --------------------------------------------------------------

void HelloReq::encode(ByteWriter& w) const {
  w.u32(game_build);
  w.u32(mf3_version);
  w.hash(hook_set_sha256);
  w.hash(mod_set_sha256);
  w.hash(save_sha256);
  w.string(player_name);
  w.u32(client_caps);
}

Result<HelloReq> HelloReq::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  HelloReq m;
  m.game_build = r.u32();
  m.mf3_version = r.u32();
  m.hook_set_sha256 = r.hash();
  m.mod_set_sha256 = r.hash();
  m.save_sha256 = r.hash();
  m.player_name = r.string(kMaxPlayerName);
  m.client_caps = r.u32();
  return done(r, m);
}

// ---- HelloAccept -----------------------------------------------------------

void HelloAccept::encode(ByteWriter& w) const {
  w.u32(client_id);
  w.u32(assigned_company_id);
  w.u64(world_session_nonce);
  w.u64(lua_seed);
  w.u32(state_sum_interval_ticks);
  w.u32(tick_rate_hz);
  w.hash(save_sha256);
  w.u64(start_tick);
  w.u32(input_delay_ticks);
  w.u8(paused ? 1 : 0);
  w.u8(sim_speed);
  w.u32(static_cast<std::uint32_t>(peers.size()));
  for (const PeerInfo& p : peers) {
    write_peer_info(w, p);
  }
}

Result<HelloAccept> HelloAccept::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  HelloAccept m;
  m.client_id = r.u32();
  m.assigned_company_id = r.u32();
  m.world_session_nonce = r.u64();
  m.lua_seed = r.u64();
  m.state_sum_interval_ticks = r.u32();
  m.tick_rate_hz = r.u32();
  m.save_sha256 = r.hash();
  m.start_tick = r.u64();
  m.input_delay_ticks = r.u32();
  m.paused = read_bool(r);
  m.sim_speed = r.u8();
  if (r.ok() && !is_valid_sim_speed(m.sim_speed)) {
    r.set_error(Errc::BadValue);
  }
  // Minimal PeerInfo: client_id(4) + company_id(4) + name_len(2) = 10 bytes.
  const std::uint32_t n = r.count(10, kMaxPeersInHello);
  m.peers.reserve(n);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    m.peers.push_back(read_peer_info(r));
  }
  return done(r, m);
}

// ---- HelloReject -----------------------------------------------------------

void HelloReject::encode(ByteWriter& w) const {
  w.u16(static_cast<std::uint16_t>(reason));
  w.string(message);
}

Result<HelloReject> HelloReject::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  HelloReject m;
  const std::uint16_t reason = r.u16();
  if (r.ok() && !in_range(reason, RejectReason::ProtoMismatch, RejectReason::SessionInProgress)) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<RejectReason>(reason);
  m.message = r.string(kMaxMessageText);
  return done(r, m);
}

// ---- Heartbeat -------------------------------------------------------------

void HeartbeatPing::encode(ByteWriter& w) const { w.u64(timestamp_us); }

Result<HeartbeatPing> HeartbeatPing::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  HeartbeatPing m;
  m.timestamp_us = r.u64();
  return done(r, m);
}

void HeartbeatPong::encode(ByteWriter& w) const {
  w.u64(echo_timestamp_us);
  w.u64(completed_tick);
}

Result<HeartbeatPong> HeartbeatPong::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  HeartbeatPong m;
  m.echo_timestamp_us = r.u64();
  m.completed_tick = r.u64();
  return done(r, m);
}

// ---- Disconnect ------------------------------------------------------------

void Disconnect::encode(ByteWriter& w) const {
  w.u16(static_cast<std::uint16_t>(reason));
  w.string(message);
}

Result<Disconnect> Disconnect::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  Disconnect m;
  const std::uint16_t reason = r.u16();
  if (r.ok() && !in_range(reason, DisconnectReason::Normal,
                          static_cast<DisconnectReason>(kMaxDisconnectReason))) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<DisconnectReason>(reason);
  m.message = r.string(kMaxMessageText);
  return done(r, m);
}

// ---- PeerJoined / PeerLeft / JoinReady / SessionStart ----------------------

void PeerJoined::encode(ByteWriter& w) const {
  write_peer_info(w, peer);
  w.u64(join_tick);
}

Result<PeerJoined> PeerJoined::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  PeerJoined m;
  m.peer = read_peer_info(r);
  m.join_tick = r.u64();
  return done(r, m);
}

void PeerLeft::encode(ByteWriter& w) const {
  w.u32(client_id);
  w.u16(static_cast<std::uint16_t>(reason));
  w.u64(leave_tick);
}

Result<PeerLeft> PeerLeft::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  PeerLeft m;
  m.client_id = r.u32();
  const std::uint16_t reason = r.u16();
  if (r.ok() && !in_range(reason, DisconnectReason::Normal,
                          static_cast<DisconnectReason>(kMaxDisconnectReason))) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<DisconnectReason>(reason);
  m.leave_tick = r.u64();
  return done(r, m);
}

void JoinReady::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.hash(loaded_save_sha256);
  w.u8(ok ? 1 : 0);
}

Result<JoinReady> JoinReady::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  JoinReady m;
  m.world_session_nonce = r.u64();
  m.loaded_save_sha256 = r.hash();
  m.ok = read_bool(r);
  return done(r, m);
}

void SessionStart::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(start_tick);
  w.u8(paused ? 1 : 0);
  w.u8(sim_speed);
}

Result<SessionStart> SessionStart::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  SessionStart m;
  m.world_session_nonce = r.u64();
  m.start_tick = r.u64();
  m.paused = read_bool(r);
  m.sim_speed = r.u8();
  if (r.ok() && !is_valid_sim_speed(m.sim_speed)) {
    r.set_error(Errc::BadValue);
  }
  return done(r, m);
}

// ---- ModManifest / ModSyncStatus / LobbyStart --------------------------------

void ModManifestMsg::encode(ByteWriter& w) const {
  const auto bytes = encode_manifest(manifest);
  if (!bytes) {
    w.mark_failed();
    return;
  }
  w.raw(*bytes);
}

Result<ModManifestMsg> ModManifestMsg::decode(std::span<const std::uint8_t> payload) {
  auto manifest = decode_manifest(payload);
  if (!manifest) {
    return fail(manifest.error());
  }
  return ModManifestMsg{std::move(*manifest)};
}

void ModSyncStatusMsg::encode(ByteWriter& w) const {
  const auto bytes = encode_status(status);
  if (!bytes) {
    w.mark_failed();
    return;
  }
  w.raw(*bytes);
}

Result<ModSyncStatusMsg> ModSyncStatusMsg::decode(std::span<const std::uint8_t> payload) {
  auto status = decode_status(payload);
  if (!status) {
    return fail(status.error());
  }
  return ModSyncStatusMsg{std::move(*status)};
}

void LobbyStart::encode(ByteWriter& /*w*/) const {}

Result<LobbyStart> LobbyStart::decode(std::span<const std::uint8_t> payload) {
  const ByteReader r(payload);
  LobbyStart m;
  return done(r, m);
}

// ---- LobbyState / LobbyReady -------------------------------------------------

namespace {
// Upper bound of one encoded status inside LOBBY_STATE (kMaxLobbyIssuesPerPlayer issues).
constexpr std::size_t kMaxLobbyStatusBytes = std::size_t{64} * 1024;
// client_id(4) + name_len(2) + ready(1) + issue_count(4) + status_len(4)
constexpr std::size_t kMinLobbyPlayerBytes = 15;
}  // namespace

void LobbyStateMsg::encode(ByteWriter& w) const {
  if (save_name.size() > kMaxLobbySaveName || players.size() > kMaxLobbyPlayers) {
    w.mark_failed();
    return;
  }
  w.string(save_name);
  w.hash(save_sha256);
  w.u32(static_cast<std::uint32_t>(players.size()));
  for (const LobbyPlayer& p : players) {
    if (p.player_name.size() > kMaxPlayerName ||
        p.status.issues.size() > kMaxLobbyIssuesPerPlayer) {
      w.mark_failed();
      return;
    }
    w.u32(p.client_id);
    w.string(p.player_name);
    w.u8(p.ready ? 1 : 0);
    w.u32(p.issue_count);
    const auto status = encode_status(p.status);
    if (!status || status->size() > kMaxLobbyStatusBytes) {
      w.mark_failed();
      return;
    }
    w.blob(*status);
  }
}

Result<LobbyStateMsg> LobbyStateMsg::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbyStateMsg m;
  m.save_name = r.string(kMaxLobbySaveName);
  m.save_sha256 = r.hash();
  const std::uint32_t n = r.count(kMinLobbyPlayerBytes, kMaxLobbyPlayers);
  m.players.reserve(n);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    LobbyPlayer p;
    p.client_id = r.u32();
    p.player_name = r.string(kMaxPlayerName);
    p.ready = read_bool(r);
    p.issue_count = r.u32();
    const auto bytes = r.blob(kMaxLobbyStatusBytes);
    if (!r.ok()) {
      break;
    }
    auto status = decode_status(bytes);
    if (!status) {
      r.set_error(status.error());
      break;
    }
    if (status->issues.size() > kMaxLobbyIssuesPerPlayer || status->issues.size() > p.issue_count) {
      r.set_error(Errc::BadValue);
      break;
    }
    p.status = std::move(*status);
    m.players.push_back(std::move(p));
  }
  return done(r, m);
}

void LobbyReady::encode(ByteWriter& w) const { w.u8(ready ? 1 : 0); }

Result<LobbyReady> LobbyReady::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbyReady m;
  m.ready = read_bool(r);
  return done(r, m);
}

// ---- CmdSubmit -------------------------------------------------------------

void CmdSubmit::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(client_seq);
  w.u32(acting_company_id);
  w.u16(static_cast<std::uint16_t>(cmd_kind));
  w.u8(bbox.has_value() ? 1 : 0);
  if (bbox) {
    for (const std::int32_t v : *bbox) {
      w.i32(v);
    }
  }
  w.blob(cmd_data);
}

Result<CmdSubmit> CmdSubmit::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  CmdSubmit m;
  m.world_session_nonce = r.u64();
  m.client_seq = r.u64();
  m.acting_company_id = r.u32();
  m.cmd_kind = static_cast<CmdKind>(r.u16());
  if (read_bool(r)) {
    BBoxQ8 box{};
    for (std::int32_t& v : box) {
      v = r.i32();
    }
    m.bbox = box;
  }
  const auto data = r.blob(kMaxCmdData);
  m.cmd_data.assign(data.begin(), data.end());
  return done(r, m);
}

// ---- CmdAck ----------------------------------------------------------------

void CmdAck::encode(ByteWriter& w) const {
  w.u64(client_seq);
  w.u8(accepted ? 1 : 0);
  w.u16(static_cast<std::uint16_t>(reject_reason));
  w.u64(scheduled_tick);
}

Result<CmdAck> CmdAck::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  CmdAck m;
  m.client_seq = r.u64();
  m.accepted = read_bool(r);
  const std::uint16_t reason = r.u16();
  if (r.ok() && !in_range(reason, CmdRejectReason::None, CmdRejectReason::PayloadTooLarge)) {
    r.set_error(Errc::BadValue);
  }
  m.reject_reason = static_cast<CmdRejectReason>(reason);
  m.scheduled_tick = r.u64();
  if (r.ok() && m.accepted != (m.reject_reason == CmdRejectReason::None)) {
    r.set_error(Errc::BadValue);
  }
  if (r.ok() && !m.accepted && m.scheduled_tick != 0) {
    r.set_error(Errc::BadValue);
  }
  return done(r, m);
}

// ---- TickBundle ------------------------------------------------------------

void TickBundle::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(target_tick);
  w.u64(granted_tick);
  w.u8(paused ? 1 : 0);
  w.u8(sim_speed);
  w.u32(static_cast<std::uint32_t>(cmds.size()));
  for (const BundleCmd& c : cmds) {
    w.u32(c.acting_company_id);
    w.u32(c.client_id);
    w.u64(c.client_seq);
    w.u16(static_cast<std::uint16_t>(c.cmd_kind));
    w.blob(c.cmd_data);
  }
}

Result<TickBundle> TickBundle::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  TickBundle m;
  m.world_session_nonce = r.u64();
  m.target_tick = r.u64();
  m.granted_tick = r.u64();
  m.paused = read_bool(r);
  m.sim_speed = r.u8();
  if (r.ok() && (m.granted_tick < m.target_tick || !is_valid_sim_speed(m.sim_speed))) {
    r.set_error(Errc::BadValue);
  }
  // Minimal element: company(4) + client(4) + seq(8) + kind(2) + len(4).
  const std::uint32_t n = r.count(22, kMaxBundleCommands);
  m.cmds.reserve(n);
  std::size_t total_cmd_bytes = 0;
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    BundleCmd c;
    c.acting_company_id = r.u32();
    c.client_id = r.u32();
    c.client_seq = r.u64();
    c.cmd_kind = static_cast<CmdKind>(r.u16());
    const auto data = r.blob(kMaxCmdData);
    total_cmd_bytes += data.size();
    if (total_cmd_bytes > kMaxBundleCmdBytes) {
      r.set_error(Errc::TooLarge);
      break;
    }
    c.cmd_data.assign(data.begin(), data.end());
    m.cmds.push_back(std::move(c));
  }
  return done(r, m);
}

// ---- TickDone --------------------------------------------------------------

void TickDone::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(completed_tick);
}

Result<TickDone> TickDone::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  TickDone m;
  m.world_session_nonce = r.u64();
  m.completed_tick = r.u64();
  return done(r, m);
}

// ---- SimControlReq ---------------------------------------------------------

void SimControlReq::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(client_seq);
  w.u8(static_cast<std::uint8_t>(action));
  w.u8(value);
}

Result<SimControlReq> SimControlReq::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  SimControlReq m;
  m.world_session_nonce = r.u64();
  m.client_seq = r.u64();
  const std::uint8_t raw_action = r.u8();
  if (r.ok() && !in_range(raw_action, SimControlAction::SetPause, SimControlAction::SetSpeed)) {
    r.set_error(Errc::BadValue);
  }
  m.action = static_cast<SimControlAction>(raw_action);
  m.value = r.u8();
  if (r.ok()) {
    if (m.action == SimControlAction::SetPause && m.value > 1) {
      r.set_error(Errc::BadValue);
    }
    if (m.action == SimControlAction::SetSpeed && !is_valid_sim_speed(m.value)) {
      r.set_error(Errc::BadValue);
    }
  }
  return done(r, m);
}

// ---- StateSum --------------------------------------------------------------

void StateSum::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(tick);
  w.u32(static_cast<std::uint32_t>(sums.size()));
  for (const SumEntry& s : sums) {
    w.u16(s.sum_id);
    w.u64(s.value);
  }
}

Result<StateSum> StateSum::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  StateSum m;
  m.world_session_nonce = r.u64();
  m.tick = r.u64();
  const std::uint32_t n = r.count(10, kMaxStateSums);
  m.sums.reserve(n);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    SumEntry s;
    s.sum_id = r.u16();
    s.value = r.u64();
    m.sums.push_back(s);
  }
  return done(r, m);
}

// ---- DesyncNotice ----------------------------------------------------------

void DesyncNotice::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(tick);
  w.u16(sum_id);
}

Result<DesyncNotice> DesyncNotice::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  DesyncNotice m;
  m.world_session_nonce = r.u64();
  m.tick = r.u64();
  m.sum_id = r.u16();
  return done(r, m);
}

// ---- Resync ----------------------------------------------------------------

void ResyncStart::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u8(static_cast<std::uint8_t>(codec));
  w.u64(compressed_bytes);
  w.u64(uncompressed_bytes);
  w.u64(new_world_session_nonce);
  w.u64(new_start_tick);
  w.hash(save_sha256);
}

Result<ResyncStart> ResyncStart::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncStart m;
  m.transfer_id = r.u64();
  const std::uint8_t codec = r.u8();
  if (r.ok() && codec != static_cast<std::uint8_t>(ResyncCodec::ZstdFrame)) {
    r.set_error(Errc::BadValue);
  }
  m.codec = static_cast<ResyncCodec>(codec);
  m.compressed_bytes = r.u64();
  m.uncompressed_bytes = r.u64();
  m.new_world_session_nonce = r.u64();
  m.new_start_tick = r.u64();
  m.save_sha256 = r.hash();
  return done(r, m);
}

void ResyncChunk::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u64(byte_offset);
  w.blob(data);
}

Result<ResyncChunk> ResyncChunk::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncChunk m;
  m.transfer_id = r.u64();
  m.byte_offset = r.u64();
  const auto data = r.blob(kMaxResyncChunk);
  m.data.assign(data.begin(), data.end());
  return done(r, m);
}

void ResyncEnd::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u64(compressed_bytes);
  w.hash(save_sha256);
}

Result<ResyncEnd> ResyncEnd::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncEnd m;
  m.transfer_id = r.u64();
  m.compressed_bytes = r.u64();
  m.save_sha256 = r.hash();
  return done(r, m);
}

void ResyncReady::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u8(loaded_ok ? 1 : 0);
  w.hash(loaded_save_sha256);
}

Result<ResyncReady> ResyncReady::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncReady m;
  m.transfer_id = r.u64();
  m.loaded_ok = read_bool(r);
  m.loaded_save_sha256 = r.hash();
  return done(r, m);
}

void ResyncAbort::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u16(static_cast<std::uint16_t>(reason));
}

Result<ResyncAbort> ResyncAbort::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncAbort m;
  m.transfer_id = r.u64();
  const std::uint16_t reason = r.u16();
  if (r.ok() && !in_range(reason, DisconnectReason::Normal,
                          static_cast<DisconnectReason>(kMaxDisconnectReason))) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<DisconnectReason>(reason);
  return done(r, m);
}

// ---- Lobby save transfer ---------------------------------------------------

std::string_view lobby_save_error_name(LobbySaveError error) noexcept {
  switch (error) {
    case LobbySaveError::Unavailable:
      return "unavailable";
    case LobbySaveError::TooLarge:
      return "too_large";
    case LobbySaveError::ReadFailed:
      return "read_failed";
    case LobbySaveError::HashMismatch:
      return "hash_mismatch";
    case LobbySaveError::WriteFailed:
      return "write_failed";
    case LobbySaveError::Timeout:
      return "timeout";
    case LobbySaveError::Cancelled:
      return "cancelled";
    case LobbySaveError::BadStream:
      return "bad_stream";
  }
  return "unknown";
}

void LobbySaveReq::encode(ByteWriter& w) const { w.hash(save_sha256); }

Result<LobbySaveReq> LobbySaveReq::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbySaveReq m;
  m.save_sha256 = r.hash();
  return done(r, m);
}

void LobbySaveStart::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u8(static_cast<std::uint8_t>(codec));
  w.u64(uncompressed_bytes);
  w.hash(save_sha256);
}

Result<LobbySaveStart> LobbySaveStart::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbySaveStart m;
  m.transfer_id = r.u64();
  const std::uint8_t codec = r.u8();
  if (r.ok() && codec != static_cast<std::uint8_t>(ResyncCodec::ZstdFrame)) {
    r.set_error(Errc::BadValue);
  }
  m.codec = static_cast<ResyncCodec>(codec);
  m.uncompressed_bytes = r.u64();
  m.save_sha256 = r.hash();
  return done(r, m);
}

void LobbySaveChunk::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u64(byte_offset);
  w.blob(data);
}

Result<LobbySaveChunk> LobbySaveChunk::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbySaveChunk m;
  m.transfer_id = r.u64();
  m.byte_offset = r.u64();
  const auto data = r.blob(kMaxResyncChunk);
  if (r.ok() && data.empty()) {
    r.set_error(Errc::BadValue);
  }
  m.data.assign(data.begin(), data.end());
  return done(r, m);
}

void LobbySaveEnd::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u64(compressed_bytes);
  w.hash(save_sha256);
}

Result<LobbySaveEnd> LobbySaveEnd::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbySaveEnd m;
  m.transfer_id = r.u64();
  m.compressed_bytes = r.u64();
  m.save_sha256 = r.hash();
  return done(r, m);
}

void LobbySaveAbort::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u8(static_cast<std::uint8_t>(error));
}

Result<LobbySaveAbort> LobbySaveAbort::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  LobbySaveAbort m;
  m.transfer_id = r.u64();
  const std::uint8_t error = r.u8();
  if (r.ok() && (error == 0 || error > kMaxLobbySaveError)) {
    r.set_error(Errc::BadValue);
  }
  m.error = static_cast<LobbySaveError>(error);
  return done(r, m);
}

}  // namespace mf3::core
