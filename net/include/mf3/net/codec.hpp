#pragma once

// Wire message structures and strict binary codec for the lockstep network
// protocol (see docs/NET_DESIGN.md).
// - Little-endian, fixed-width integers, zero floating-point fields.
// - Every string/blob/array count is validated against remaining bytes and hard
//   limits before allocation.
// - Commands carry an opaque payload (`OpaqueCommand`), decoupled from TF3's
//   native `CmdData::*` layout.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "mf3/net/types.hpp"

namespace mf3::net {

inline constexpr std::uint32_t kPacketMagic = 0x33464D21U;  // bytes 21 4D 46 33, "!MF3"
inline constexpr std::uint16_t kProtocolVersion = 1;
inline constexpr std::size_t kPacketHeaderSize = 16;

inline constexpr std::uint32_t kPreHandshakeMaxPayload = 4096U;             // 4 KiB
inline constexpr std::uint32_t kMaxPayload = 1024U * 1024U;                 // 1 MiB
inline constexpr std::size_t kMaxPlayerName = 64;                           // bytes
inline constexpr std::size_t kMaxMessageText = 512;                         // bytes
inline constexpr std::size_t kMaxPeersInHello = 64;                         // peers
inline constexpr std::size_t kMaxOpaqueCmdBytes = std::size_t{16} * 1024;   // 16 KiB
inline constexpr std::size_t kMaxBundleCommands = 4096;                     // commands/tick
inline constexpr std::size_t kMaxBundleCmdBytes = std::size_t{512} * 1024;  // 512 KiB/tick
inline constexpr std::size_t kMaxChecksumComponents = 256;                  // entries/checksum
inline constexpr std::size_t kMaxSaveChunkBytes = std::size_t{256} * 1024;  // 256 KiB/chunk

enum class MsgType : std::uint16_t {
  // Session & lifecycle (0x00xx)
  HelloReq = 0x0001,
  HelloAccept = 0x0002,
  HelloReject = 0x0003,
  HeartbeatPing = 0x0004,
  HeartbeatPong = 0x0005,
  Disconnect = 0x0006,
  PeerJoined = 0x0007,
  PeerLeft = 0x0008,
  JoinReady = 0x0009,
  SessionStart = 0x000A,

  // Lockstep & sim control (0x01xx)
  CmdSubmit = 0x0101,
  CmdAck = 0x0102,
  TickBundle = 0x0103,
  TickAck = 0x0104,
  SimControlReq = 0x0105,

  // Desync detection & save transfer (0x02xx)
  StateChecksum = 0x0201,
  DesyncNotice = 0x0202,
  SaveTransferStart = 0x0203,
  SaveTransferChunk = 0x0204,
  SaveTransferEnd = 0x0205,
};

[[nodiscard]] bool is_known_msg_type(std::uint16_t raw) noexcept;
[[nodiscard]] bool is_valid_sim_speed(std::uint8_t speed) noexcept;
[[nodiscard]] bool is_valid_player_name(std::string_view name) noexcept;

// ---- Shared records --------------------------------------------------------

struct PeerInfo {
  ClientId client_id = 0;
  CompanyId company_id = 0;
  std::string player_name;

  friend bool operator==(const PeerInfo&, const PeerInfo&) = default;
};

// Opaque command payload. `cmd_type_tag` is an optional coarse tag (0 = raw
// untagged, or a future CmdData::* variant index). The wire codec does not
// interpret `payload`.
struct OpaqueCommand {
  std::uint16_t cmd_type_tag = 0;
  Bytes payload;

  friend bool operator==(const OpaqueCommand&, const OpaqueCommand&) = default;
};

struct ScheduledCommand {
  CompanyId acting_company_id = 0;
  ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  OpaqueCommand command;

  friend bool operator==(const ScheduledCommand&, const ScheduledCommand&) = default;
};

struct ChecksumComponent {
  std::uint16_t component_id = 0;
  std::uint64_t value = 0;

  friend bool operator==(const ChecksumComponent&, const ChecksumComponent&) = default;
};

// Deterministic 64-bit FNV-1a over components sorted by component_id.
[[nodiscard]] std::uint64_t compute_combined_checksum(
    std::span<const ChecksumComponent> components);

// ---- Session messages (0x00xx) ---------------------------------------------

struct HelloReq {
  static constexpr MsgType kType = MsgType::HelloReq;
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  Hash256 bridge_sha256{};
  Hash256 mod_set_sha256{};
  bool has_local_save = false;
  Hash256 save_sha256{};
  std::string player_name;
  std::uint32_t client_caps = 0;

  friend bool operator==(const HelloReq&, const HelloReq&) = default;
};

struct HelloAccept {
  static constexpr MsgType kType = MsgType::HelloAccept;
  ClientId client_id = 0;
  CompanyId assigned_company_id = 0;
  WorldNonce world_session_nonce = 0;
  std::uint64_t lua_seed = 0;
  Tick start_tick = 0;
  std::uint32_t input_delay_ticks = 2;
  std::uint32_t checksum_interval_ticks = 30;
  std::uint32_t tick_rate_hz = 5;
  std::uint8_t sim_speed = 1;
  bool paused = false;
  Hash256 save_sha256{};
  bool need_save_transfer = false;
  std::vector<PeerInfo> peers;

  friend bool operator==(const HelloAccept&, const HelloAccept&) = default;
};

enum class RejectReason : std::uint16_t {
  ProtoMismatch = 1,
  BuildMismatch = 2,
  BridgeHashMismatch = 3,
  ModMismatch = 4,
  SaveMismatch = 5,
  ServerFull = 6,
  FailClosed = 7,
  BadHandshake = 8,
};

// Wire layout frozen across protocol versions so ProtoMismatch is always readable.
struct HelloReject {
  static constexpr MsgType kType = MsgType::HelloReject;
  RejectReason reason = RejectReason::BadHandshake;
  std::uint16_t host_proto_ver = kProtocolVersion;
  std::string message;

  friend bool operator==(const HelloReject&, const HelloReject&) = default;
};

struct HeartbeatPing {
  static constexpr MsgType kType = MsgType::HeartbeatPing;
  std::uint64_t ping_id = 0;
  TimeMs sender_time_ms = 0;

  friend bool operator==(const HeartbeatPing&, const HeartbeatPing&) = default;
};

struct HeartbeatPong {
  static constexpr MsgType kType = MsgType::HeartbeatPong;
  std::uint64_t ping_id = 0;
  TimeMs echo_sender_time_ms = 0;
  Tick completed_tick = 0;

  friend bool operator==(const HeartbeatPong&, const HeartbeatPong&) = default;
};

enum class DisconnectReason : std::uint16_t {
  Normal = 1,
  ProtoError = 2,
  Timeout = 3,
  Desync = 4,
  SyncFailed = 5,
  HostShutdown = 6,
  Kicked = 7,
  FailClosedLocal = 8,
};

struct Disconnect {
  static constexpr MsgType kType = MsgType::Disconnect;
  DisconnectReason reason = DisconnectReason::Normal;
  std::string message;

  friend bool operator==(const Disconnect&, const Disconnect&) = default;
};

struct PeerJoined {
  static constexpr MsgType kType = MsgType::PeerJoined;
  PeerInfo peer;
  Tick join_tick = 0;

  friend bool operator==(const PeerJoined&, const PeerJoined&) = default;
};

struct PeerLeft {
  static constexpr MsgType kType = MsgType::PeerLeft;
  ClientId client_id = 0;
  DisconnectReason reason = DisconnectReason::Normal;
  Tick leave_tick = 0;

  friend bool operator==(const PeerLeft&, const PeerLeft&) = default;
};

struct JoinReady {
  static constexpr MsgType kType = MsgType::JoinReady;
  WorldNonce world_session_nonce = 0;
  Hash256 loaded_save_sha256{};
  bool ok = false;

  friend bool operator==(const JoinReady&, const JoinReady&) = default;
};

struct SessionStart {
  static constexpr MsgType kType = MsgType::SessionStart;
  WorldNonce world_session_nonce = 0;
  Tick start_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  friend bool operator==(const SessionStart&, const SessionStart&) = default;
};

// ---- Lockstep & sim control messages (0x01xx) ------------------------------

struct CmdSubmit {
  static constexpr MsgType kType = MsgType::CmdSubmit;
  WorldNonce world_session_nonce = 0;
  std::uint64_t client_seq = 0;
  CompanyId acting_company_id = 0;
  OpaqueCommand command;

  friend bool operator==(const CmdSubmit&, const CmdSubmit&) = default;
};

enum class CmdRejectReason : std::uint16_t {
  None = 0,
  InvalidNonce = 1,
  NotReady = 2,
  QueueFull = 3,
  OutOfOrderSeq = 4,
  PayloadTooLarge = 5,
  PermissionDenied = 6,
  DesyncHalted = 7,
};

struct CmdAck {
  static constexpr MsgType kType = MsgType::CmdAck;
  WorldNonce world_session_nonce = 0;
  std::uint64_t client_seq = 0;
  bool accepted = false;
  CmdRejectReason reject_reason = CmdRejectReason::None;
  Tick scheduled_tick = 0;

  friend bool operator==(const CmdAck&, const CmdAck&) = default;
};

struct TickBundle {
  static constexpr MsgType kType = MsgType::TickBundle;
  WorldNonce world_session_nonce = 0;
  Tick target_tick = 0;
  Tick granted_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;
  std::vector<ScheduledCommand> cmds;

  friend bool operator==(const TickBundle&, const TickBundle&) = default;
};

struct TickAck {
  static constexpr MsgType kType = MsgType::TickAck;
  WorldNonce world_session_nonce = 0;
  Tick completed_tick = 0;

  friend bool operator==(const TickAck&, const TickAck&) = default;
};

enum class SimControlAction : std::uint8_t {
  SetPause = 1,
  SetSpeed = 2,
};

struct SimControlReq {
  static constexpr MsgType kType = MsgType::SimControlReq;
  WorldNonce world_session_nonce = 0;
  std::uint64_t client_seq = 0;
  SimControlAction action = SimControlAction::SetPause;
  std::uint8_t value = 0;

  friend bool operator==(const SimControlReq&, const SimControlReq&) = default;
};

// ---- Desync detection & save transfer messages (0x02xx) --------------------

struct StateChecksum {
  static constexpr MsgType kType = MsgType::StateChecksum;
  WorldNonce world_session_nonce = 0;
  Tick tick = 0;
  std::uint64_t combined_hash = 0;
  std::vector<ChecksumComponent> components;

  friend bool operator==(const StateChecksum&, const StateChecksum&) = default;
};

struct DesyncNotice {
  static constexpr MsgType kType = MsgType::DesyncNotice;
  WorldNonce world_session_nonce = 0;
  Tick tick = 0;
  ClientId diverging_client_id = 0;
  std::uint16_t first_diverging_component_id = 0;  // 0 = combined_hash only
  std::uint64_t host_value = 0;
  std::uint64_t client_value = 0;

  friend bool operator==(const DesyncNotice&, const DesyncNotice&) = default;
};

struct SaveTransferStart {
  static constexpr MsgType kType = MsgType::SaveTransferStart;
  std::uint64_t transfer_id = 0;
  WorldNonce new_world_session_nonce = 0;
  Tick start_tick = 0;
  std::uint64_t total_bytes = 0;
  Hash256 save_sha256{};

  friend bool operator==(const SaveTransferStart&, const SaveTransferStart&) = default;
};

struct SaveTransferChunk {
  static constexpr MsgType kType = MsgType::SaveTransferChunk;
  std::uint64_t transfer_id = 0;
  std::uint64_t byte_offset = 0;
  Bytes data;

  friend bool operator==(const SaveTransferChunk&, const SaveTransferChunk&) = default;
};

struct SaveTransferEnd {
  static constexpr MsgType kType = MsgType::SaveTransferEnd;
  std::uint64_t transfer_id = 0;

  friend bool operator==(const SaveTransferEnd&, const SaveTransferEnd&) = default;
};

// ---- Framing & top-level codec ---------------------------------------------

using Message = std::variant<HelloReq, HelloAccept, HelloReject, HeartbeatPing, HeartbeatPong,
                             Disconnect, PeerJoined, PeerLeft, JoinReady, SessionStart, CmdSubmit,
                             CmdAck, TickBundle, TickAck, SimControlReq, StateChecksum,
                             DesyncNotice, SaveTransferStart, SaveTransferChunk, SaveTransferEnd>;

struct PacketHeader {
  std::uint16_t proto_ver = kProtocolVersion;
  MsgType msg_type = MsgType::HelloReq;
  std::uint32_t flags = 0;
  std::uint32_t payload_len = 0;

  friend bool operator==(const PacketHeader&, const PacketHeader&) = default;
};

struct DecodedPacket {
  PacketHeader header;
  Message message;

  friend bool operator==(const DecodedPacket&, const DecodedPacket&) = default;
};

[[nodiscard]] std::array<std::uint8_t, kPacketHeaderSize> encode_header(
    const PacketHeader& header) noexcept;

[[nodiscard]] Result<PacketHeader> decode_header(std::span<const std::uint8_t> packet,
                                                 bool enforce_version = true,
                                                 std::uint32_t max_payload = kMaxPayload) noexcept;

[[nodiscard]] Result<Bytes> encode_packet(const Message& message,
                                          std::uint32_t max_payload = kMaxPayload,
                                          std::uint16_t proto_ver = kProtocolVersion);

[[nodiscard]] Result<DecodedPacket> decode_packet(std::span<const std::uint8_t> packet,
                                                  bool enforce_version = true,
                                                  std::uint32_t max_payload = kMaxPayload);

}  // namespace mf3::net
