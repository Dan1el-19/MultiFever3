#include "mf3/net/codec.hpp"

#include <algorithm>
#include <utility>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::net {
namespace {

using mf3::core::ByteReader;
using mf3::core::ByteWriter;

template <class E>
bool in_range(std::uint32_t raw, E lo, E hi) noexcept {
  return raw >= static_cast<std::uint32_t>(lo) && raw <= static_cast<std::uint32_t>(hi);
}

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

void write_opaque_cmd(ByteWriter& w, const OpaqueCommand& c) {
  w.u16(c.cmd_type_tag);
  w.blob(c.payload);
}

OpaqueCommand read_opaque_cmd(ByteReader& r) {
  OpaqueCommand c;
  c.cmd_type_tag = r.u16();
  const auto data = r.blob(kMaxOpaqueCmdBytes);
  c.payload.assign(data.begin(), data.end());
  return c;
}

MsgType message_type_of(const Message& msg) {
  return std::visit([]<class T>(const T&) noexcept { return T::kType; }, msg);
}

void encode_payload_into(ByteWriter& w, const HelloReq& m) {
  w.u32(m.game_build);
  w.u32(m.mf3_version);
  w.hash(m.bridge_sha256);
  w.hash(m.mod_set_sha256);
  w.u8(m.has_local_save ? 1 : 0);
  if (m.has_local_save) {
    w.hash(m.save_sha256);
  }
  w.string(m.player_name);
  w.u32(m.client_caps);
}

void encode_payload_into(ByteWriter& w, const HelloAccept& m) {
  w.u32(m.client_id);
  w.u32(m.assigned_company_id);
  w.u64(m.world_session_nonce);
  w.u64(m.lua_seed);
  w.u64(m.start_tick);
  w.u32(m.input_delay_ticks);
  w.u32(m.checksum_interval_ticks);
  w.u32(m.tick_rate_hz);
  w.u8(m.sim_speed);
  w.u8(m.paused ? 1 : 0);
  w.hash(m.save_sha256);
  w.u8(m.need_save_transfer ? 1 : 0);
  w.u32(static_cast<std::uint32_t>(m.peers.size()));
  for (const PeerInfo& p : m.peers) {
    write_peer_info(w, p);
  }
}

void encode_payload_into(ByteWriter& w, const HelloReject& m) {
  w.u16(static_cast<std::uint16_t>(m.reason));
  w.u16(m.host_proto_ver);
  w.string(m.message);
}

void encode_payload_into(ByteWriter& w, const HeartbeatPing& m) {
  w.u64(m.ping_id);
  w.u64(m.sender_time_ms);
}

void encode_payload_into(ByteWriter& w, const HeartbeatPong& m) {
  w.u64(m.ping_id);
  w.u64(m.echo_sender_time_ms);
  w.u64(m.completed_tick);
}

void encode_payload_into(ByteWriter& w, const Disconnect& m) {
  w.u16(static_cast<std::uint16_t>(m.reason));
  w.string(m.message);
}

void encode_payload_into(ByteWriter& w, const PeerJoined& m) {
  write_peer_info(w, m.peer);
  w.u64(m.join_tick);
}

void encode_payload_into(ByteWriter& w, const PeerLeft& m) {
  w.u32(m.client_id);
  w.u16(static_cast<std::uint16_t>(m.reason));
  w.u64(m.leave_tick);
}

void encode_payload_into(ByteWriter& w, const JoinReady& m) {
  w.u64(m.world_session_nonce);
  w.hash(m.loaded_save_sha256);
  w.u8(m.ok ? 1 : 0);
}

void encode_payload_into(ByteWriter& w, const SessionStart& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.start_tick);
  w.u8(m.paused ? 1 : 0);
  w.u8(m.sim_speed);
}

void encode_payload_into(ByteWriter& w, const CmdSubmit& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.client_seq);
  w.u32(m.acting_company_id);
  write_opaque_cmd(w, m.command);
}

void encode_payload_into(ByteWriter& w, const CmdAck& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.client_seq);
  w.u8(m.accepted ? 1 : 0);
  w.u16(static_cast<std::uint16_t>(m.reject_reason));
  w.u64(m.scheduled_tick);
}

void encode_payload_into(ByteWriter& w, const TickBundle& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.target_tick);
  w.u64(m.granted_tick);
  w.u8(m.paused ? 1 : 0);
  w.u8(m.sim_speed);
  w.u32(static_cast<std::uint32_t>(m.cmds.size()));
  for (const ScheduledCommand& c : m.cmds) {
    w.u32(c.acting_company_id);
    w.u32(c.client_id);
    w.u64(c.client_seq);
    write_opaque_cmd(w, c.command);
  }
}

void encode_payload_into(ByteWriter& w, const TickAck& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.completed_tick);
}

void encode_payload_into(ByteWriter& w, const SimControlReq& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.client_seq);
  w.u8(static_cast<std::uint8_t>(m.action));
  w.u8(m.value);
}

void encode_payload_into(ByteWriter& w, const StateChecksum& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.tick);
  w.u64(m.combined_hash);
  w.u32(static_cast<std::uint32_t>(m.components.size()));
  for (const ChecksumComponent& c : m.components) {
    w.u16(c.component_id);
    w.u64(c.value);
  }
}

void encode_payload_into(ByteWriter& w, const DesyncNotice& m) {
  w.u64(m.world_session_nonce);
  w.u64(m.tick);
  w.u32(m.diverging_client_id);
  w.u16(m.first_diverging_component_id);
  w.u64(m.host_value);
  w.u64(m.client_value);
}

void encode_payload_into(ByteWriter& w, const SaveTransferStart& m) {
  w.u64(m.transfer_id);
  w.u64(m.new_world_session_nonce);
  w.u64(m.start_tick);
  w.u64(m.total_bytes);
  w.hash(m.save_sha256);
}

void encode_payload_into(ByteWriter& w, const SaveTransferChunk& m) {
  w.u64(m.transfer_id);
  w.u64(m.byte_offset);
  w.blob(m.data);
}

void encode_payload_into(ByteWriter& w, const SaveTransferEnd& m) { w.u64(m.transfer_id); }

Result<Message> decode_payload(MsgType type, std::span<const std::uint8_t> payload) {
  ByteReader r(payload);

  const auto finish_msg = [&r](Message msg) -> Result<Message> {
    if (const auto f = r.finish(); !f) {
      return fail(f.error());
    }
    return msg;
  };

  switch (type) {
    case MsgType::HelloReq: {
      HelloReq m;
      m.game_build = r.u32();
      m.mf3_version = r.u32();
      m.bridge_sha256 = r.hash();
      m.mod_set_sha256 = r.hash();
      m.has_local_save = read_bool(r);
      if (m.has_local_save) {
        m.save_sha256 = r.hash();
      }
      m.player_name = r.string(kMaxPlayerName);
      m.client_caps = r.u32();
      return finish_msg(std::move(m));
    }
    case MsgType::HelloAccept: {
      HelloAccept m;
      m.client_id = r.u32();
      m.assigned_company_id = r.u32();
      m.world_session_nonce = r.u64();
      m.lua_seed = r.u64();
      m.start_tick = r.u64();
      m.input_delay_ticks = r.u32();
      m.checksum_interval_ticks = r.u32();
      m.tick_rate_hz = r.u32();
      m.sim_speed = r.u8();
      if (r.ok() && !is_valid_sim_speed(m.sim_speed)) {
        r.set_error(Errc::BadValue);
      }
      m.paused = read_bool(r);
      m.save_sha256 = r.hash();
      m.need_save_transfer = read_bool(r);
      // Min PeerInfo: client(4) + company(4) + name_len(2) = 10 B.
      const std::uint32_t n = r.count(10, kMaxPeersInHello);
      m.peers.reserve(n);
      for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        m.peers.push_back(read_peer_info(r));
      }
      return finish_msg(std::move(m));
    }
    case MsgType::HelloReject: {
      HelloReject m;
      const std::uint16_t raw = r.u16();
      if (r.ok() && !in_range(raw, RejectReason::ProtoMismatch, RejectReason::BadHandshake)) {
        r.set_error(Errc::BadValue);
      }
      m.reason = static_cast<RejectReason>(raw);
      m.host_proto_ver = r.u16();
      m.message = r.string(kMaxMessageText);
      return finish_msg(std::move(m));
    }
    case MsgType::HeartbeatPing: {
      HeartbeatPing m;
      m.ping_id = r.u64();
      m.sender_time_ms = r.u64();
      return finish_msg(m);
    }
    case MsgType::HeartbeatPong: {
      HeartbeatPong m;
      m.ping_id = r.u64();
      m.echo_sender_time_ms = r.u64();
      m.completed_tick = r.u64();
      return finish_msg(m);
    }
    case MsgType::Disconnect: {
      Disconnect m;
      const std::uint16_t raw = r.u16();
      if (r.ok() && !in_range(raw, DisconnectReason::Normal, DisconnectReason::FailClosedLocal)) {
        r.set_error(Errc::BadValue);
      }
      m.reason = static_cast<DisconnectReason>(raw);
      m.message = r.string(kMaxMessageText);
      return finish_msg(std::move(m));
    }
    case MsgType::PeerJoined: {
      PeerJoined m;
      m.peer = read_peer_info(r);
      m.join_tick = r.u64();
      return finish_msg(std::move(m));
    }
    case MsgType::PeerLeft: {
      PeerLeft m;
      m.client_id = r.u32();
      const std::uint16_t raw = r.u16();
      if (r.ok() && !in_range(raw, DisconnectReason::Normal, DisconnectReason::FailClosedLocal)) {
        r.set_error(Errc::BadValue);
      }
      m.reason = static_cast<DisconnectReason>(raw);
      m.leave_tick = r.u64();
      return finish_msg(m);
    }
    case MsgType::JoinReady: {
      JoinReady m;
      m.world_session_nonce = r.u64();
      m.loaded_save_sha256 = r.hash();
      m.ok = read_bool(r);
      return finish_msg(m);
    }
    case MsgType::SessionStart: {
      SessionStart m;
      m.world_session_nonce = r.u64();
      m.start_tick = r.u64();
      m.paused = read_bool(r);
      m.sim_speed = r.u8();
      if (r.ok() && !is_valid_sim_speed(m.sim_speed)) {
        r.set_error(Errc::BadValue);
      }
      return finish_msg(m);
    }
    case MsgType::CmdSubmit: {
      CmdSubmit m;
      m.world_session_nonce = r.u64();
      m.client_seq = r.u64();
      m.acting_company_id = r.u32();
      m.command = read_opaque_cmd(r);
      return finish_msg(std::move(m));
    }
    case MsgType::CmdAck: {
      CmdAck m;
      m.world_session_nonce = r.u64();
      m.client_seq = r.u64();
      m.accepted = read_bool(r);
      const std::uint16_t raw = r.u16();
      if (r.ok() && !in_range(raw, CmdRejectReason::None, CmdRejectReason::DesyncHalted)) {
        r.set_error(Errc::BadValue);
      }
      m.reject_reason = static_cast<CmdRejectReason>(raw);
      m.scheduled_tick = r.u64();
      if (r.ok() && m.accepted != (m.reject_reason == CmdRejectReason::None)) {
        r.set_error(Errc::BadValue);
      }
      if (r.ok() && !m.accepted && m.scheduled_tick != 0) {
        r.set_error(Errc::BadValue);
      }
      return finish_msg(m);
    }
    case MsgType::TickBundle: {
      TickBundle m;
      m.world_session_nonce = r.u64();
      m.target_tick = r.u64();
      m.granted_tick = r.u64();
      m.paused = read_bool(r);
      m.sim_speed = r.u8();
      if (r.ok() && (m.granted_tick < m.target_tick || !is_valid_sim_speed(m.sim_speed))) {
        r.set_error(Errc::BadValue);
      }
      // Min ScheduledCommand: company(4) + client(4) + seq(8) + tag(2) + len(4) = 22 B.
      const std::uint32_t n = r.count(22, kMaxBundleCommands);
      m.cmds.reserve(n);
      std::size_t total_cmd_bytes = 0;
      for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        ScheduledCommand c;
        c.acting_company_id = r.u32();
        c.client_id = r.u32();
        c.client_seq = r.u64();
        c.command = read_opaque_cmd(r);
        total_cmd_bytes += c.command.payload.size();
        if (total_cmd_bytes > kMaxBundleCmdBytes) {
          r.set_error(Errc::TooLarge);
          break;
        }
        m.cmds.push_back(std::move(c));
      }
      return finish_msg(std::move(m));
    }
    case MsgType::TickAck: {
      TickAck m;
      m.world_session_nonce = r.u64();
      m.completed_tick = r.u64();
      return finish_msg(m);
    }
    case MsgType::SimControlReq: {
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
      return finish_msg(m);
    }
    case MsgType::StateChecksum: {
      StateChecksum m;
      m.world_session_nonce = r.u64();
      m.tick = r.u64();
      m.combined_hash = r.u64();
      // Min ChecksumComponent: id(2) + value(8) = 10 B.
      const std::uint32_t n = r.count(10, kMaxChecksumComponents);
      m.components.reserve(n);
      for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        ChecksumComponent c;
        c.component_id = r.u16();
        c.value = r.u64();
        m.components.push_back(c);
      }
      return finish_msg(std::move(m));
    }
    case MsgType::DesyncNotice: {
      DesyncNotice m;
      m.world_session_nonce = r.u64();
      m.tick = r.u64();
      m.diverging_client_id = r.u32();
      m.first_diverging_component_id = r.u16();
      m.host_value = r.u64();
      m.client_value = r.u64();
      return finish_msg(m);
    }
    case MsgType::SaveTransferStart: {
      SaveTransferStart m;
      m.transfer_id = r.u64();
      m.new_world_session_nonce = r.u64();
      m.start_tick = r.u64();
      m.total_bytes = r.u64();
      m.save_sha256 = r.hash();
      return finish_msg(m);
    }
    case MsgType::SaveTransferChunk: {
      SaveTransferChunk m;
      m.transfer_id = r.u64();
      m.byte_offset = r.u64();
      const auto data = r.blob(kMaxSaveChunkBytes);
      m.data.assign(data.begin(), data.end());
      return finish_msg(std::move(m));
    }
    case MsgType::SaveTransferEnd: {
      SaveTransferEnd m;
      m.transfer_id = r.u64();
      return finish_msg(m);
    }
  }
  return fail(Errc::UnknownMsgType);
}

}  // namespace

bool is_known_msg_type(std::uint16_t raw) noexcept {
  switch (static_cast<MsgType>(raw)) {
    case MsgType::HelloReq:
    case MsgType::HelloAccept:
    case MsgType::HelloReject:
    case MsgType::HeartbeatPing:
    case MsgType::HeartbeatPong:
    case MsgType::Disconnect:
    case MsgType::PeerJoined:
    case MsgType::PeerLeft:
    case MsgType::JoinReady:
    case MsgType::SessionStart:
    case MsgType::CmdSubmit:
    case MsgType::CmdAck:
    case MsgType::TickBundle:
    case MsgType::TickAck:
    case MsgType::SimControlReq:
    case MsgType::StateChecksum:
    case MsgType::DesyncNotice:
    case MsgType::SaveTransferStart:
    case MsgType::SaveTransferChunk:
    case MsgType::SaveTransferEnd:
      return true;
  }
  return false;
}

bool is_valid_sim_speed(std::uint8_t speed) noexcept {
  return speed == 0 || speed == 1 || speed == 2 || speed == 4;
}

bool is_valid_player_name(std::string_view name) noexcept {
  if (name.empty() || name.size() > kMaxPlayerName) {
    return false;
  }
  for (const char c : name) {
    const auto u = static_cast<unsigned char>(c);
    if (u < 0x20U || u == 0x7FU) {
      return false;
    }
  }
  return true;
}

std::uint64_t compute_combined_checksum(std::span<const ChecksumComponent> components) {
  std::vector<ChecksumComponent> sorted(components.begin(), components.end());
  std::ranges::sort(sorted, {}, &ChecksumComponent::component_id);

  constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
  constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
  std::uint64_t h = kFnvOffset;
  const auto mix_byte = [&h](std::uint8_t b) noexcept {
    h ^= b;
    h *= kFnvPrime;
  };

  for (const ChecksumComponent& c : sorted) {
    mix_byte(static_cast<std::uint8_t>(c.component_id));
    mix_byte(static_cast<std::uint8_t>(static_cast<unsigned>(c.component_id) >> 8U));
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
      mix_byte(static_cast<std::uint8_t>(c.value >> shift));
    }
  }
  return h;
}

std::array<std::uint8_t, kPacketHeaderSize> encode_header(const PacketHeader& header) noexcept {
  std::array<std::uint8_t, kPacketHeaderSize> out{};
  const auto put16 = [&out](std::size_t at, std::uint16_t v) noexcept {
    out[at] = static_cast<std::uint8_t>(v);
    out[at + 1] = static_cast<std::uint8_t>(static_cast<unsigned>(v) >> 8U);
  };
  const auto put32 = [&out](std::size_t at, std::uint32_t v) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      out[at + i] = static_cast<std::uint8_t>(v >> (8U * static_cast<unsigned>(i)));
    }
  };
  put32(0x00, kPacketMagic);
  put16(0x04, header.proto_ver);
  put16(0x06, static_cast<std::uint16_t>(header.msg_type));
  put32(0x08, header.flags);
  put32(0x0C, header.payload_len);
  return out;
}

Result<PacketHeader> decode_header(std::span<const std::uint8_t> packet, bool enforce_version,
                                   std::uint32_t max_payload) noexcept {
  if (packet.size() < kPacketHeaderSize) {
    return fail(Errc::Truncated);
  }
  const auto read16 = [&packet](std::size_t at) noexcept -> std::uint16_t {
    const auto lo = static_cast<unsigned>(packet[at]);
    const auto hi = static_cast<unsigned>(packet[at + 1]);
    return static_cast<std::uint16_t>(lo | (hi << 8U));
  };
  const auto read32 = [&read16](std::size_t at) noexcept -> std::uint32_t {
    return static_cast<std::uint32_t>(read16(at)) |
           (static_cast<std::uint32_t>(read16(at + 2)) << 16U);
  };
  const std::uint32_t magic = read32(0x00);
  PacketHeader h;
  h.proto_ver = read16(0x04);
  const std::uint16_t raw_type = read16(0x06);
  h.flags = read32(0x08);
  h.payload_len = read32(0x0C);

  if (magic != kPacketMagic) {
    return fail(Errc::BadMagic);
  }
  if (h.flags != 0) {
    return fail(Errc::BadFlags);
  }
  if (!is_known_msg_type(raw_type)) {
    return fail(Errc::UnknownMsgType);
  }
  h.msg_type = static_cast<MsgType>(raw_type);
  if (enforce_version && h.proto_ver != kProtocolVersion) {
    return fail(Errc::BadVersion);
  }
  if (h.payload_len > max_payload) {
    return fail(Errc::TooLarge);
  }
  return h;
}

Result<Bytes> encode_packet(const Message& message, std::uint32_t max_payload,
                            std::uint16_t proto_ver) {
  Bytes payload;
  ByteWriter w(payload);
  std::visit([&w](const auto& msg) { encode_payload_into(w, msg); }, message);
  if (!w.ok() || payload.size() > max_payload) {
    return fail(Errc::TooLarge);
  }

  PacketHeader h;
  h.proto_ver = proto_ver;
  h.msg_type = message_type_of(message);
  h.flags = 0;
  h.payload_len = static_cast<std::uint32_t>(payload.size());
  const auto head = encode_header(h);

  Bytes out;
  out.reserve(kPacketHeaderSize + payload.size());
  out.insert(out.end(), head.begin(), head.end());
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

Result<DecodedPacket> decode_packet(std::span<const std::uint8_t> packet, bool enforce_version,
                                    std::uint32_t max_payload) {
  const auto header = decode_header(packet, enforce_version, max_payload);
  if (!header) {
    return fail(header.error());
  }
  const std::size_t expected_total =
      kPacketHeaderSize + static_cast<std::size_t>(header->payload_len);
  if (packet.size() < expected_total) {
    return fail(Errc::Truncated);
  }
  if (packet.size() > expected_total) {
    return fail(Errc::TrailingBytes);
  }
  auto msg = decode_payload(header->msg_type, packet.subspan(kPacketHeaderSize));
  if (!msg) {
    return fail(msg.error());
  }
  return DecodedPacket{.header = *header, .message = std::move(*msg)};
}

}  // namespace mf3::net
