#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

inline constexpr std::uint32_t kMagic = 0x33464D21U;  // bytes 21 4D 46 33, "!MF3"
inline constexpr std::uint16_t kProtoVersion = 1;
inline constexpr std::size_t kHeaderSize = 16;

enum class MsgType : std::uint16_t {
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
  ModManifest = 0x000B,     // host to client, lobby phase (docs/MOD_SYNC.md)
  ModSyncStatus = 0x000C,   // client to host, lobby phase
  LobbyStart = 0x000D,      // host to client, lobby phase
  LobbyState = 0x000E,      // host to client, lobby phase (players, ready marks, save)
  LobbyReady = 0x000F,      // client to host, lobby phase (ready mark)
  LobbySaveReq = 0x0010,    // client to host, lobby phase: send me the lobby save (D-128)
  LobbySaveStart = 0x0011,  // host to client, lobby save transfer
  LobbySaveChunk = 0x0012,  // host to client, lobby save transfer
  LobbySaveEnd = 0x0013,    // host to client, lobby save transfer
  LobbySaveAbort = 0x0014,  // either direction, lobby save transfer
  CmdSubmit = 0x0101,
  CmdAck = 0x0102,
  TickBundle = 0x0103,
  TickDone = 0x0104,
  // 0x0105 reserved for v2 PID pacing.
  SimControlReq = 0x0106,
  StateSum = 0x0201,
  DesyncNotice = 0x0202,
  ResyncStart = 0x0203,
  ResyncChunk = 0x0204,
  ResyncEnd = 0x0205,
  ResyncReady = 0x0206,
  ResyncAbort = 0x0207,
};

[[nodiscard]] bool is_known_msg_type(std::uint16_t raw) noexcept;

struct FrameHeader {
  std::uint16_t proto_ver = kProtoVersion;
  MsgType msg_type = MsgType::HelloReq;
  std::uint32_t flags = 0;  // reserved, must be 0 in v1
  std::uint32_t payload_len = 0;

  friend bool operator==(const FrameHeader&, const FrameHeader&) = default;
};

struct Frame {
  FrameHeader header;
  Bytes payload;
};

struct FrameLimits {
  std::uint32_t pre_handshake_max_payload = 1U << 12;
  std::uint32_t established_max_payload = 1U << 20;
};

enum class Phase : std::uint8_t {
  PreHandshake,  // no HELLO_ACCEPT yet: small limit, proto_ver not enforced
  Established,   // proto_ver must equal kProtoVersion, normal limit
};

[[nodiscard]] std::array<std::uint8_t, kHeaderSize> encode_header(const FrameHeader& h) noexcept;

// Serializes header + payload. Fails with TooLarge above `max_payload`.
[[nodiscard]] Result<Bytes> encode_frame(
    MsgType type, std::span<const std::uint8_t> payload,
    std::uint32_t max_payload = FrameLimits{}.established_max_payload,
    std::uint16_t proto_ver = kProtoVersion);

// Incremental stream decoder. Feed whatever the transport delivers (any
// fragmentation) and poll for complete frames. The header is validated as soon
// as its 16 bytes arrive, before waiting for (or allocating) the payload, so a
// hostile length cannot make the decoder buffer more than the limit. After the
// first error the decoder is failed for good and keeps returning that error.
class FrameDecoder {
 public:
  explicit FrameDecoder(FrameLimits limits = {}) noexcept : limits_(limits) {}

  void set_phase(Phase p) noexcept { phase_ = p; }
  [[nodiscard]] Phase phase() const noexcept { return phase_; }

  void feed(std::span<const std::uint8_t> data);

  // nullopt: more bytes needed. Otherwise a frame or the (sticky) error.
  [[nodiscard]] std::optional<Result<Frame>> poll();

 private:
  FrameLimits limits_;
  Phase phase_ = Phase::PreHandshake;
  Bytes buf_;
  std::size_t consumed_ = 0;
  std::optional<Errc> failed_;
};

}  // namespace mf3::core
