#include "mf3/core/net/protocol.hpp"

#include <utility>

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

}  // namespace

// ---- HelloReq --------------------------------------------------------------

void HelloReq::encode(ByteWriter& w) const {
  w.u32(game_build);
  w.u32(mf3_version);
  w.hash(hook_set_sha256);
  w.hash(mod_set_sha256);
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
  if (r.ok() && !in_range(reason, RejectReason::ProtoMismatch, RejectReason::BadHandshake)) {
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
  if (r.ok() && !in_range(reason, DisconnectReason::Normal, DisconnectReason::FailClosedLocal)) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<DisconnectReason>(reason);
  m.message = r.string(kMaxMessageText);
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
  if (r.ok() && !in_range(reason, CmdRejectReason::None, CmdRejectReason::QueueFull)) {
    r.set_error(Errc::BadValue);
  }
  m.reject_reason = static_cast<CmdRejectReason>(reason);
  m.scheduled_tick = r.u64();
  if (r.ok() && m.accepted != (m.reject_reason == CmdRejectReason::None)) {
    r.set_error(Errc::BadValue);
  }
  return done(r, m);
}

// ---- TickBundle ------------------------------------------------------------

void TickBundle::encode(ByteWriter& w) const {
  w.u64(world_session_nonce);
  w.u64(target_tick);
  w.u64(granted_tick);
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
  // Minimal element: company(4) + client(4) + seq(8) + kind(2) + len(4).
  const std::uint32_t n = r.count(22, kMaxBundleCommands);
  if (r.ok() && m.granted_tick < m.target_tick) {
    r.set_error(Errc::BadValue);
  }
  m.cmds.reserve(n);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    BundleCmd c;
    c.acting_company_id = r.u32();
    c.client_id = r.u32();
    c.client_seq = r.u64();
    c.cmd_kind = static_cast<CmdKind>(r.u16());
    const auto data = r.blob(kMaxCmdData);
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

void ResyncEnd::encode(ByteWriter& w) const { w.u64(transfer_id); }

Result<ResyncEnd> ResyncEnd::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncEnd m;
  m.transfer_id = r.u64();
  return done(r, m);
}

void ResyncReady::encode(ByteWriter& w) const {
  w.u64(transfer_id);
  w.u8(loaded_ok ? 1 : 0);
}

Result<ResyncReady> ResyncReady::decode(std::span<const std::uint8_t> payload) {
  ByteReader r(payload);
  ResyncReady m;
  m.transfer_id = r.u64();
  m.loaded_ok = read_bool(r);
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
  if (r.ok() && !in_range(reason, DisconnectReason::Normal, DisconnectReason::FailClosedLocal)) {
    r.set_error(Errc::BadValue);
  }
  m.reason = static_cast<DisconnectReason>(reason);
  return done(r, m);
}

}  // namespace mf3::core
