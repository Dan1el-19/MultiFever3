#include "mf3/core/net/frame.hpp"

#include <algorithm>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {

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
    case MsgType::ModManifest:
    case MsgType::ModSyncStatus:
    case MsgType::LobbyStart:
    case MsgType::LobbyState:
    case MsgType::LobbyReady:
    case MsgType::LobbySaveReq:
    case MsgType::LobbySaveStart:
    case MsgType::LobbySaveChunk:
    case MsgType::LobbySaveEnd:
    case MsgType::LobbySaveAbort:
    case MsgType::CmdSubmit:
    case MsgType::CmdAck:
    case MsgType::TickBundle:
    case MsgType::TickDone:
    case MsgType::SimControlReq:
    case MsgType::StateSum:
    case MsgType::DesyncNotice:
    case MsgType::ResyncStart:
    case MsgType::ResyncChunk:
    case MsgType::ResyncEnd:
    case MsgType::ResyncReady:
    case MsgType::ResyncAbort:
      return true;
  }
  return false;
}

std::array<std::uint8_t, kHeaderSize> encode_header(const FrameHeader& h) noexcept {
  std::array<std::uint8_t, kHeaderSize> out{};
  const auto put32 = [&out](std::size_t at, std::uint32_t v) {
    for (std::size_t i = 0; i < 4; ++i) {
      out[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    }
  };
  const auto put16 = [&out](std::size_t at, std::uint16_t v) {
    out[at] = static_cast<std::uint8_t>(v);
    out[at + 1] = static_cast<std::uint8_t>(v >> 8);
  };
  put32(0x00, kMagic);
  put16(0x04, h.proto_ver);
  put16(0x06, static_cast<std::uint16_t>(h.msg_type));
  put32(0x08, h.flags);
  put32(0x0C, h.payload_len);
  return out;
}

Result<Bytes> encode_frame(MsgType type, std::span<const std::uint8_t> payload,
                           std::uint32_t max_payload, std::uint16_t proto_ver) {
  if (payload.size() > max_payload) {
    return fail(Errc::TooLarge);
  }
  FrameHeader h;
  h.proto_ver = proto_ver;
  h.msg_type = type;
  h.payload_len = static_cast<std::uint32_t>(payload.size());
  const auto head = encode_header(h);
  Bytes out;
  out.reserve(kHeaderSize + payload.size());
  out.insert(out.end(), head.begin(), head.end());
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

void FrameDecoder::feed(std::span<const std::uint8_t> data) {
  if (failed_) {
    return;  // do not buffer anything after a protocol error
  }
  if (consumed_ != 0 && consumed_ >= buf_.size() / 2) {
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(consumed_));
    consumed_ = 0;
  }
  buf_.insert(buf_.end(), data.begin(), data.end());
}

std::optional<Result<Frame>> FrameDecoder::poll() {
  if (failed_) {
    return Result<Frame>(fail(*failed_));
  }
  const std::size_t avail = buf_.size() - consumed_;
  if (avail < kHeaderSize) {
    return std::nullopt;
  }

  ByteReader r(std::span<const std::uint8_t>(buf_).subspan(consumed_, kHeaderSize));
  const std::uint32_t magic = r.u32();
  FrameHeader h;
  h.proto_ver = r.u16();
  const std::uint16_t raw_type = r.u16();
  h.flags = r.u32();
  h.payload_len = r.u32();

  const auto reject_with = [this](Errc e) -> std::optional<Result<Frame>> {
    failed_ = e;
    buf_.clear();
    consumed_ = 0;
    return Result<Frame>(fail(e));
  };

  if (magic != kMagic) {
    return reject_with(Errc::BadMagic);
  }
  if (h.flags != 0) {
    return reject_with(Errc::BadFlags);
  }
  if (!is_known_msg_type(raw_type)) {
    return reject_with(Errc::UnknownMsgType);
  }
  h.msg_type = static_cast<MsgType>(raw_type);
  if (phase_ == Phase::Established && h.proto_ver != kProtoVersion) {
    return reject_with(Errc::BadVersion);
  }
  const std::uint32_t limit = phase_ == Phase::PreHandshake ? limits_.pre_handshake_max_payload
                                                            : limits_.established_max_payload;
  if (h.payload_len > limit) {
    return reject_with(Errc::TooLarge);
  }
  if (avail < kHeaderSize + h.payload_len) {
    return std::nullopt;
  }

  Frame f;
  f.header = h;
  const auto start = buf_.begin() + static_cast<std::ptrdiff_t>(consumed_ + kHeaderSize);
  f.payload.assign(start, start + static_cast<std::ptrdiff_t>(h.payload_len));
  consumed_ += kHeaderSize + h.payload_len;
  return f;
}

}  // namespace mf3::core
