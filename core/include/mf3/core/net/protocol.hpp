#pragma once

// Message structs and codecs for docs/PROTOCOL.md (v1). Every struct has
//   static constexpr MsgType kType;
//   void encode(ByteWriter&) const;
//   static Result<T> decode(std::span<const std::uint8_t> payload);
// decode() is strict: unknown enum values, oversized lengths/counts and
// trailing bytes are errors.

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/net/byte_io.hpp"
#include "mf3/core/net/frame.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

inline constexpr std::size_t kMaxPlayerName = 64;    // bytes
inline constexpr std::size_t kMaxMessageText = 512;  // bytes, reject/disconnect text
// Fixed fields of HELLO_ACCEPT (82 B) + worst-case PeerInfo (4+4+2+64 = 74 B)
// must always fit within FrameLimits::pre_handshake_max_payload (4096 B).
inline constexpr std::size_t kHelloAcceptFixedBytes = 82;
inline constexpr std::size_t kMaxPeerInfoBytes = 4 + 4 + 2 + kMaxPlayerName;
inline constexpr std::size_t kMaxPeersInHello =
    (FrameLimits{}.pre_handshake_max_payload - kHelloAcceptFixedBytes) /
    kMaxPeerInfoBytes;  // 54 active peers in HELLO_ACCEPT
inline constexpr std::size_t kMaxCmdData =
    std::size_t{512} * 1024;                             // protocol constant: max bytes per command
inline constexpr std::size_t kMaxBundleCommands = 4096;  // commands per TICK_BUNDLE
inline constexpr std::size_t kMaxBundleCmdBytes =
    std::size_t{512} * 1024;                        // command payload bytes per TICK_BUNDLE
inline constexpr std::size_t kMaxStateSums = 1024;  // entries per STATE_SUM
inline constexpr std::size_t kMaxResyncChunk =
    std::size_t{256} * 1024;  // bytes of data per RESYNC_CHUNK

[[nodiscard]] constexpr bool is_valid_sim_speed(std::uint8_t speed) noexcept {
  return speed == 0 || speed == 1 || speed == 2 || speed == 4;
}

// ---- Session ---------------------------------------------------------------

struct PeerInfo {
  ClientId client_id = 0;
  CompanyId company_id = 0;
  std::string player_name;

  friend bool operator==(const PeerInfo&, const PeerInfo&) = default;
};

struct HelloReq {
  static constexpr MsgType kType = MsgType::HelloReq;
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;  // major<<16 | minor<<8 | patch
  Hash256 hook_set_sha256{};
  Hash256 mod_set_sha256{};
  Hash256 save_sha256{};
  std::string player_name;
  std::uint32_t client_caps = 0;  // reserved, send 0, ignore unknown bits

  void encode(ByteWriter& w) const;
  static Result<HelloReq> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const HelloReq&, const HelloReq&) = default;
};

struct HelloAccept {
  static constexpr MsgType kType = MsgType::HelloAccept;
  ClientId client_id = 0;
  CompanyId assigned_company_id = 0;
  WorldNonce world_session_nonce = 0;
  std::uint64_t lua_seed = 0;
  std::uint32_t state_sum_interval_ticks = 0;
  std::uint32_t tick_rate_hz = 5;
  Hash256 save_sha256{};
  Tick start_tick = 0;
  std::uint32_t input_delay_ticks = 2;
  bool paused = false;
  std::uint8_t sim_speed = 1;
  std::vector<PeerInfo> peers;

  void encode(ByteWriter& w) const;
  static Result<HelloAccept> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const HelloAccept&, const HelloAccept&) = default;
};

enum class RejectReason : std::uint16_t {
  ProtoMismatch = 1,
  BuildMismatch = 2,
  HookHashMismatch = 3,
  ModMismatch = 4,
  ServerFull = 5,
  FailClosed = 6,
  BadHandshake = 7,
  SaveMismatch = 8,
  SessionInProgress = 9,
};

struct HelloReject {
  static constexpr MsgType kType = MsgType::HelloReject;
  RejectReason reason = RejectReason::BadHandshake;
  std::string message;

  void encode(ByteWriter& w) const;
  static Result<HelloReject> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const HelloReject&, const HelloReject&) = default;
};

struct HeartbeatPing {
  static constexpr MsgType kType = MsgType::HeartbeatPing;
  std::uint64_t timestamp_us = 0;

  void encode(ByteWriter& w) const;
  static Result<HeartbeatPing> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const HeartbeatPing&, const HeartbeatPing&) = default;
};

struct HeartbeatPong {
  static constexpr MsgType kType = MsgType::HeartbeatPong;
  std::uint64_t echo_timestamp_us = 0;
  Tick completed_tick = 0;

  void encode(ByteWriter& w) const;
  static Result<HeartbeatPong> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const HeartbeatPong&, const HeartbeatPong&) = default;
};

enum class DisconnectReason : std::uint16_t {
  Normal = 1,
  ProtoError = 2,
  Timeout = 3,
  ResyncFailed = 4,
  HostShutdown = 5,
  Kicked = 6,
  FailClosedLocal = 7,
  ResyncTimeout = 8,
  ResyncHashMismatch = 9,
  ResyncTooLarge = 10,
};

// Highest valid DisconnectReason; keep equal to the last enumerator above. Decoders of
// Disconnect, PeerLeft and ResyncAbort accept 1..kMaxDisconnectReason.
inline constexpr std::uint16_t kMaxDisconnectReason =
    static_cast<std::uint16_t>(DisconnectReason::ResyncTooLarge);

struct Disconnect {
  static constexpr MsgType kType = MsgType::Disconnect;
  DisconnectReason reason = DisconnectReason::Normal;
  std::string message;

  void encode(ByteWriter& w) const;
  static Result<Disconnect> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const Disconnect&, const Disconnect&) = default;
};

struct PeerJoined {
  static constexpr MsgType kType = MsgType::PeerJoined;
  PeerInfo peer;
  Tick join_tick = 0;

  void encode(ByteWriter& w) const;
  static Result<PeerJoined> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const PeerJoined&, const PeerJoined&) = default;
};

struct PeerLeft {
  static constexpr MsgType kType = MsgType::PeerLeft;
  ClientId client_id = 0;
  DisconnectReason reason = DisconnectReason::Normal;
  Tick leave_tick = 0;

  void encode(ByteWriter& w) const;
  static Result<PeerLeft> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const PeerLeft&, const PeerLeft&) = default;
};

struct JoinReady {
  static constexpr MsgType kType = MsgType::JoinReady;
  WorldNonce world_session_nonce = 0;
  Hash256 loaded_save_sha256{};
  bool ok = false;

  void encode(ByteWriter& w) const;
  static Result<JoinReady> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const JoinReady&, const JoinReady&) = default;
};

struct SessionStart {
  static constexpr MsgType kType = MsgType::SessionStart;
  WorldNonce world_session_nonce = 0;
  Tick start_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;

  void encode(ByteWriter& w) const;
  static Result<SessionStart> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const SessionStart&, const SessionStart&) = default;
};

// ---- Lobby phase (mod synchronization, docs/MOD_SYNC.md) --------------------

// Host to client, once, right after HELLO_ACCEPT of a client that set kCapModhubSync. The payload
// is exactly encode_manifest() (mod_sync_codec.hpp); decode applies validate_manifest. Legal only
// after HELLO_ACCEPT, so the 1 MiB established-frame limit applies (kMaxManifestBytes).
struct ModManifestMsg {
  static constexpr MsgType kType = MsgType::ModManifest;
  ModSyncManifest manifest;

  void encode(ByteWriter& w) const;
  static Result<ModManifestMsg> decode(std::span<const std::uint8_t> payload);
};

// Client to host, any number of times while in the lobby. The payload is exactly encode_status().
struct ModSyncStatusMsg {
  static constexpr MsgType kType = MsgType::ModSyncStatus;
  ModSyncStatus status;

  void encode(ByteWriter& w) const;
  static Result<ModSyncStatusMsg> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ModSyncStatusMsg&, const ModSyncStatusMsg&) = default;
};

// Host to client: every client reported Ready; load the save and answer with JOIN_READY.
struct LobbyStart {
  static constexpr MsgType kType = MsgType::LobbyStart;

  void encode(ByteWriter& w) const;
  static Result<LobbyStart> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbyStart&, const LobbyStart&) = default;
};

inline constexpr std::size_t kMaxLobbySaveName = 256;  // bytes, LOBBY_STATE save name
// Players in one LOBBY_STATE: the host plus every client HELLO_ACCEPT can describe.
inline constexpr std::size_t kMaxLobbyPlayers = kMaxPeersInHello + 1;
// Issues per player carried in LOBBY_STATE; the host keeps the complete list, the copy for the
// other players is cut to this many (with the total in `issue_count`), so the message stays far
// below the 1 MiB established-frame limit at kMaxLobbyPlayers.
inline constexpr std::size_t kMaxLobbyIssuesPerPlayer = 16;

struct LobbyPlayer {
  ClientId client_id = 0;  // LockstepHost::kHostClientId (0) is the host
  std::string player_name;
  bool ready = false;    // the player's own ready mark (LOBBY_READY; the host's from the host)
  ModSyncStatus status;  // issues cut to kMaxLobbyIssuesPerPlayer
  std::uint32_t issue_count = 0;  // issues the player reported, before the cut

  friend bool operator==(const LobbyPlayer&, const LobbyPlayer&) = default;
};

// Host to every lobby client: the lobby as the host sees it. Sent after MOD_MANIFEST to a new lobby
// client and to all of them whenever a player, a ready mark, a status or the save changes. Each
// message replaces the previous one completely.
struct LobbyStateMsg {
  static constexpr MsgType kType = MsgType::LobbyState;
  std::string save_name;  // the save the host selected (display name / file stem), may be empty
  Hash256 save_sha256{};  // the hash JOIN_READY is checked against (equal to HELLO_ACCEPT's)
  std::vector<LobbyPlayer> players;  // the host first, then clients by client id

  void encode(ByteWriter& w) const;
  static Result<LobbyStateMsg> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbyStateMsg&, const LobbyStateMsg&) = default;
};

// Client to host while in the lobby: the player's ready mark (the menu's toggle). Independent of
// MOD_SYNC_STATUS; the host's start gate (LockstepHost::lobby_ready) is still the Ready status.
struct LobbyReady {
  static constexpr MsgType kType = MsgType::LobbyReady;
  bool ready = false;

  void encode(ByteWriter& w) const;
  static Result<LobbyReady> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbyReady&, const LobbyReady&) = default;
};

// ---- Lockstep --------------------------------------------------------------

// Raw u16 on the wire. 0 is invalid; unknown values are accepted by the codec
// and answered with UnknownCmd by the sequencer.
enum class CmdKind : std::uint16_t {
  Invalid = 0,
  ApiCmd = 1,
  NativeCmd = 2,
  // Synchronised save (docs/AUTOSAVE_DESIGN.md P1): host-only, payload = SaveNowPayload
  // (core/cmd/save_now.hpp). Every peer saves its own copy when the tick comes up.
  SaveNow = 3,
};

// Axis-aligned box {min_x, min_y, min_z, max_x, max_y, max_z} in Q24.8 (1/256 m).
using BBoxQ8 = std::array<std::int32_t, 6>;

struct CmdSubmit {
  static constexpr MsgType kType = MsgType::CmdSubmit;
  WorldNonce world_session_nonce = 0;
  std::uint64_t client_seq = 0;
  CompanyId acting_company_id = 0;
  CmdKind cmd_kind = CmdKind::Invalid;
  std::optional<BBoxQ8> bbox;
  Bytes cmd_data;

  void encode(ByteWriter& w) const;
  static Result<CmdSubmit> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const CmdSubmit&, const CmdSubmit&) = default;
};

enum class CmdRejectReason : std::uint16_t {
  None = 0,
  OwnershipDenied = 1,
  BboxConflict = 2,
  InvalidNonce = 3,
  UnknownCmd = 4,
  ResyncInProgress = 5,
  QueueFull = 6,
  OutOfOrderSeq = 7,
  PermissionDenied = 8,
  NotReady = 9,
  DesyncHalted = 10,
  PayloadTooLarge = 11,
};

// Stable names for logs (host_reason of a rejected command).
[[nodiscard]] constexpr std::string_view to_string(CmdRejectReason r) noexcept {
  switch (r) {
    case CmdRejectReason::None:
      return "none";
    case CmdRejectReason::OwnershipDenied:
      return "ownership_denied";
    case CmdRejectReason::BboxConflict:
      return "bbox_conflict";
    case CmdRejectReason::InvalidNonce:
      return "invalid_nonce";
    case CmdRejectReason::UnknownCmd:
      return "unknown_cmd";
    case CmdRejectReason::ResyncInProgress:
      return "resync_in_progress";
    case CmdRejectReason::QueueFull:
      return "queue_full";
    case CmdRejectReason::OutOfOrderSeq:
      return "out_of_order_seq";
    case CmdRejectReason::PermissionDenied:
      return "permission_denied";
    case CmdRejectReason::NotReady:
      return "not_ready";
    case CmdRejectReason::DesyncHalted:
      return "desync_halted";
    case CmdRejectReason::PayloadTooLarge:
      return "payload_too_large";
  }
  return "?";
}

struct CmdAck {
  static constexpr MsgType kType = MsgType::CmdAck;
  std::uint64_t client_seq = 0;
  bool accepted = false;
  CmdRejectReason reject_reason = CmdRejectReason::None;  // None iff accepted
  Tick scheduled_tick = 0;                                // 0 when rejected

  void encode(ByteWriter& w) const;
  static Result<CmdAck> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const CmdAck&, const CmdAck&) = default;
};

struct BundleCmd {
  CompanyId acting_company_id = 0;
  ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  CmdKind cmd_kind = CmdKind::Invalid;
  Bytes cmd_data;

  friend bool operator==(const BundleCmd&, const BundleCmd&) = default;
};

// Commands apply at the start of `target_tick`. Ticks in (target_tick,
// granted_tick] carry no commands. The client may complete ticks up to
// granted_tick. v1 hosts send granted_tick == target_tick.
struct TickBundle {
  static constexpr MsgType kType = MsgType::TickBundle;
  WorldNonce world_session_nonce = 0;
  Tick target_tick = 0;
  Tick granted_tick = 0;
  bool paused = false;
  std::uint8_t sim_speed = 1;
  std::vector<BundleCmd> cmds;

  void encode(ByteWriter& w) const;
  static Result<TickBundle> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const TickBundle&, const TickBundle&) = default;
};

struct TickDone {
  static constexpr MsgType kType = MsgType::TickDone;
  WorldNonce world_session_nonce = 0;
  Tick completed_tick = 0;

  void encode(ByteWriter& w) const;
  static Result<TickDone> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const TickDone&, const TickDone&) = default;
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

  void encode(ByteWriter& w) const;
  static Result<SimControlReq> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const SimControlReq&, const SimControlReq&) = default;
};

// ---- Desync detection and resync ------------------------------------------

struct SumEntry {
  std::uint16_t sum_id = 0;
  std::uint64_t value = 0;

  friend bool operator==(const SumEntry&, const SumEntry&) = default;
};

struct StateSum {
  static constexpr MsgType kType = MsgType::StateSum;
  WorldNonce world_session_nonce = 0;
  Tick tick = 0;
  std::vector<SumEntry> sums;

  void encode(ByteWriter& w) const;
  static Result<StateSum> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const StateSum&, const StateSum&) = default;
};

struct DesyncNotice {
  static constexpr MsgType kType = MsgType::DesyncNotice;
  WorldNonce world_session_nonce = 0;
  Tick tick = 0;
  std::uint16_t sum_id = 0;  // first diverging sum

  void encode(ByteWriter& w) const;
  static Result<DesyncNotice> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const DesyncNotice&, const DesyncNotice&) = default;
};

enum class ResyncCodec : std::uint8_t {
  ZstdFrame = 1,  // one zstd frame with content checksum
};

struct ResyncStart {
  static constexpr MsgType kType = MsgType::ResyncStart;
  std::uint64_t transfer_id = 0;
  ResyncCodec codec = ResyncCodec::ZstdFrame;
  std::uint64_t compressed_bytes = 0;  // 0 when compressed on the fly during streaming
  std::uint64_t uncompressed_bytes = 0;
  WorldNonce new_world_session_nonce = 0;
  Tick new_start_tick = 0;
  Hash256 save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<ResyncStart> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ResyncStart&, const ResyncStart&) = default;
};

struct ResyncChunk {
  static constexpr MsgType kType = MsgType::ResyncChunk;
  std::uint64_t transfer_id = 0;
  std::uint64_t byte_offset = 0;
  Bytes data;  // at most kMaxResyncChunk

  void encode(ByteWriter& w) const;
  static Result<ResyncChunk> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ResyncChunk&, const ResyncChunk&) = default;
};

struct ResyncEnd {
  static constexpr MsgType kType = MsgType::ResyncEnd;
  std::uint64_t transfer_id = 0;
  std::uint64_t compressed_bytes = 0;
  Hash256 save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<ResyncEnd> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ResyncEnd&, const ResyncEnd&) = default;
};

struct ResyncReady {
  static constexpr MsgType kType = MsgType::ResyncReady;
  std::uint64_t transfer_id = 0;
  bool loaded_ok = false;
  Hash256 loaded_save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<ResyncReady> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ResyncReady&, const ResyncReady&) = default;
};

struct ResyncAbort {
  static constexpr MsgType kType = MsgType::ResyncAbort;
  std::uint64_t transfer_id = 0;
  DisconnectReason reason = DisconnectReason::ResyncFailed;

  void encode(ByteWriter& w) const;
  static Result<ResyncAbort> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const ResyncAbort&, const ResyncAbort&) = default;
};

// ---- Lobby save transfer (D-128) --------------------------------------------
// The host streams the save it selected for the lobby to a client that asks for it, before
// LOBBY_START, so a join without that save can still take part. The stream is one zstd frame,
// as in a resync, but the client only writes the file and never loads it. Legal only in the lobby
// phase (a client that set kCapModhubSync and was sent MOD_MANIFEST, before LOBBY_START).

enum class LobbySaveError : std::uint8_t {
  Unavailable = 1,   // the host offers no save, or not the one asked for
  TooLarge = 2,      // over the host's or the client's size limit
  ReadFailed = 3,    // the host cannot read its save
  HashMismatch = 4,  // the bytes do not hash to the announced save_sha256
  WriteFailed = 5,   // the client cannot store the save
  Timeout = 6,       // no progress within the stall limit
  Cancelled = 7,     // the lobby started, the save changed or a peer gave up
  BadStream = 8,     // malformed or out-of-order transfer data
};
inline constexpr std::uint8_t kMaxLobbySaveError = 8;
[[nodiscard]] std::string_view lobby_save_error_name(LobbySaveError error) noexcept;

// Client to host: send the lobby save whose hash is `save_sha256` (LOBBY_STATE's save hash).
struct LobbySaveReq {
  static constexpr MsgType kType = MsgType::LobbySaveReq;
  Hash256 save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<LobbySaveReq> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbySaveReq&, const LobbySaveReq&) = default;
};

// Host to client: a transfer starts; LOBBY_SAVE_CHUNK messages with the same transfer id follow.
struct LobbySaveStart {
  static constexpr MsgType kType = MsgType::LobbySaveStart;
  std::uint64_t transfer_id = 0;
  ResyncCodec codec = ResyncCodec::ZstdFrame;
  std::uint64_t uncompressed_bytes = 0;
  Hash256 save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<LobbySaveStart> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbySaveStart&, const LobbySaveStart&) = default;
};

// Host to client: compressed bytes at `byte_offset` of the zstd frame (contiguous, in order).
struct LobbySaveChunk {
  static constexpr MsgType kType = MsgType::LobbySaveChunk;
  std::uint64_t transfer_id = 0;
  std::uint64_t byte_offset = 0;
  Bytes data;  // 1 .. kMaxResyncChunk bytes

  void encode(ByteWriter& w) const;
  static Result<LobbySaveChunk> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbySaveChunk&, const LobbySaveChunk&) = default;
};

// Host to client: the stream is complete.
struct LobbySaveEnd {
  static constexpr MsgType kType = MsgType::LobbySaveEnd;
  std::uint64_t transfer_id = 0;
  std::uint64_t compressed_bytes = 0;
  Hash256 save_sha256{};

  void encode(ByteWriter& w) const;
  static Result<LobbySaveEnd> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbySaveEnd&, const LobbySaveEnd&) = default;
};

// Either direction: the transfer `transfer_id` ends without a save. The connection stays open.
struct LobbySaveAbort {
  static constexpr MsgType kType = MsgType::LobbySaveAbort;
  std::uint64_t transfer_id = 0;
  LobbySaveError error = LobbySaveError::Cancelled;

  void encode(ByteWriter& w) const;
  static Result<LobbySaveAbort> decode(std::span<const std::uint8_t> payload);
  friend bool operator==(const LobbySaveAbort&, const LobbySaveAbort&) = default;
};

// ---- Helpers ---------------------------------------------------------------

// Payload only (no frame header). TooLarge if a string/blob does not fit its
// length prefix.
template <class T>
[[nodiscard]] Result<Bytes> encode_payload(const T& msg) {
  Bytes out;
  ByteWriter w(out);
  msg.encode(w);
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

// Complete frame (16-byte header + payload).
template <class T>
[[nodiscard]] Result<Bytes> encode_message(
    const T& msg, std::uint32_t max_payload = FrameLimits{}.established_max_payload,
    std::uint16_t proto_ver = kProtoVersion) {
  auto payload = encode_payload(msg);
  if (!payload) {
    return fail(payload.error());
  }
  return encode_frame(T::kType, *payload, max_payload, proto_ver);
}

}  // namespace mf3::core
