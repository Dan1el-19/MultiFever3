#pragma once

// Priority-framed connection over a single mf3::core::ITransport byte stream.
// - Decodes incoming bytes with mf3::core::FrameDecoder.
// - Schedules outgoing frames with strict priority Control > Lockstep > Bulk
//   without interleaving bytes inside a single frame.
// - Supports graceful close: drains queued outgoing frames (e.g. Disconnect or
//   HelloReject) before calling ITransport::close().

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>

#include "mf3/core/net/frame.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/net/transport.hpp"
#include "mf3/core/types.hpp"

namespace mf3::net {

enum class Priority : std::uint8_t {
  Control = 0,   // handshake, heartbeat, sim control, desync, disconnect
  Lockstep = 1,  // commands, acks, tick bundles, tick done, state sums
  Bulk = 2,      // resync save chunks
};

class FramedConnection {
 public:
  explicit FramedConnection(std::unique_ptr<mf3::core::ITransport> transport,
                            mf3::core::FrameLimits limits = {});

  void set_phase(mf3::core::Phase phase) noexcept { decoder_.set_phase(phase); }
  [[nodiscard]] mf3::core::Phase phase() const noexcept { return decoder_.phase(); }

  // Enqueues an already-encoded frame. Fails with Closed if closing/closed.
  [[nodiscard]] mf3::core::Result<void> enqueue_frame(Priority priority, mf3::core::Bytes frame);

  // Encodes `msg` and enqueues it on `priority`.
  template <class T>
  [[nodiscard]] mf3::core::Result<void> send_message(
      Priority priority, const T& msg,
      std::uint32_t max_payload = mf3::core::FrameLimits{}.established_max_payload,
      std::uint16_t proto_ver = mf3::core::kProtoVersion) {
    auto encoded = mf3::core::encode_message(msg, max_payload, proto_ver);
    if (!encoded) {
      return mf3::core::fail(encoded.error());
    }
    return enqueue_frame(priority, std::move(*encoded));
  }

  // Flushes queued outgoing bytes to the underlying stream. When closing
  // gracefully, closes the underlying transport once all queued bytes are sent.
  [[nodiscard]] mf3::core::Result<void> flush();

  // Reads available bytes from the underlying stream into FrameDecoder.
  // Returns Errc::Closed when the peer closed and no more bytes remain.
  [[nodiscard]] mf3::core::Result<void> pump_incoming();

  // Returns the next complete decoded frame, nullopt if incomplete, or sticky error.
  [[nodiscard]] std::optional<mf3::core::Result<mf3::core::Frame>> poll_frame() {
    return decoder_.poll();
  }

  // Stops accepting new outgoing frames, attempts an immediate flush, and
  // closes the transport as soon as all queued frames have been written.
  void close_gracefully();

  // Immediately discards outgoing buffers and closes the underlying transport.
  void close_immediately() noexcept;

  [[nodiscard]] bool is_open() const noexcept {
    return transport_ != nullptr && transport_->is_open();
  }
  [[nodiscard]] bool is_closing() const noexcept { return closing_; }
  [[nodiscard]] bool has_pending_writes() const noexcept;
  [[nodiscard]] std::size_t queued_bytes() const noexcept { return queued_bytes_; }

 private:
  void load_next_active();

  std::unique_ptr<mf3::core::ITransport> transport_;
  mf3::core::FrameDecoder decoder_;
  std::array<std::deque<mf3::core::Bytes>, 3> queues_;
  mf3::core::Bytes active_;
  std::size_t active_offset_ = 0;
  std::size_t queued_bytes_ = 0;
  bool closing_ = false;
  bool peer_closed_ = false;
};

}  // namespace mf3::net
