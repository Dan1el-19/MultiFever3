#pragma once

// Priority-framed connection over a single mf3::core::ITransport byte stream.
// - Decodes incoming bytes with mf3::core::FrameDecoder.
// - Schedules outgoing frames with strict priority Control > Lockstep > Bulk
//   without interleaving bytes inside a single frame.
// - Supports graceful close: drains queued outgoing frames, calls
//   ITransport::shutdown_write() (TCP FIN), briefly drains incoming bytes until
//   peer EOF (or eof_timeout_ms), and only then calls ITransport::close().

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>

#include "mf3/core/net/frame.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/net/transport.hpp"
#include "mf3/core/types.hpp"

namespace mf3::net {

inline constexpr std::uint64_t kDefaultEofTimeoutMs = 500;

enum class Priority : std::uint8_t {
  Control = 0,   // handshake, heartbeat, sim control, desync, disconnect
  Lockstep = 1,  // commands, acks, tick bundles, tick done, state sums
  Bulk = 2,      // resync save chunks
};

enum class CloseState : std::uint8_t {
  Open = 0,
  DrainingWrites = 1,  // flushing queued frames before shutdown_write()
  AwaitingEof = 2,     // write side shut down; draining peer bytes until EOF or timeout
  Closed = 3,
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

  // Flushes queued outgoing bytes to the underlying stream. During graceful
  // close, calls shutdown_write() once writes drain, then drains incoming bytes
  // until peer EOF or `eof_timeout_ms` before calling close().
  [[nodiscard]] mf3::core::Result<void> flush(std::optional<std::uint64_t> now_ms = std::nullopt);

  // Reads available bytes (up to `max_bytes`) from the underlying stream into
  // FrameDecoder. Returns Errc::Closed when the peer closed and no more bytes remain.
  [[nodiscard]] mf3::core::Result<void> pump_incoming(
      std::size_t max_bytes = std::numeric_limits<std::size_t>::max());

  // Returns the next complete decoded frame, nullopt if incomplete, or sticky error.
  [[nodiscard]] std::optional<mf3::core::Result<mf3::core::Frame>> poll_frame() {
    return decoder_.poll();
  }

  // Stops accepting new outgoing frames, flushes queued writes, calls
  // shutdown_write(), and waits up to `eof_timeout_ms` for peer EOF before close().
  void close_gracefully(std::optional<std::uint64_t> now_ms = std::nullopt,
                        std::uint64_t eof_timeout_ms = kDefaultEofTimeoutMs);

  // Immediately discards outgoing buffers and closes the underlying transport.
  void close_immediately() noexcept;

  [[nodiscard]] bool is_open() const noexcept {
    return transport_ != nullptr && transport_->is_open();
  }
  [[nodiscard]] bool is_closing() const noexcept { return close_state_ != CloseState::Open; }
  [[nodiscard]] CloseState close_state() const noexcept { return close_state_; }
  [[nodiscard]] bool has_pending_writes() const noexcept;
  [[nodiscard]] std::size_t queued_bytes() const noexcept { return queued_bytes_; }

 private:
  void load_next_active();
  void drain_eof();

  std::unique_ptr<mf3::core::ITransport> transport_;
  mf3::core::FrameDecoder decoder_;
  std::array<std::deque<mf3::core::Bytes>, 3> queues_;
  mf3::core::Bytes active_;
  std::size_t active_offset_ = 0;
  std::size_t queued_bytes_ = 0;
  CloseState close_state_ = CloseState::Open;
  std::uint64_t eof_timeout_ms_ = kDefaultEofTimeoutMs;
  std::optional<std::uint64_t> eof_wait_started_ms_;
  std::optional<std::chrono::steady_clock::time_point> eof_wait_started_steady_;
  bool peer_closed_ = false;
};

}  // namespace mf3::net
