#include "mf3/net/framed_connection.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace mf3::net {

FramedConnection::FramedConnection(std::unique_ptr<mf3::core::ITransport> transport,
                                   mf3::core::FrameLimits limits)
    : transport_(std::move(transport)), decoder_(limits) {}

mf3::core::Result<void> FramedConnection::enqueue_frame(Priority priority, mf3::core::Bytes frame) {
  if (close_state_ != CloseState::Open || transport_ == nullptr || !transport_->is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const auto idx = static_cast<std::size_t>(priority);
  if (idx >= queues_.size()) {
    return mf3::core::fail(mf3::core::Errc::BadValue);
  }
  queued_bytes_ += frame.size();
  queues_[idx].push_back(std::move(frame));
  return {};
}

void FramedConnection::load_next_active() {
  if (active_offset_ < active_.size()) {
    return;
  }
  active_.clear();
  active_offset_ = 0;
  for (auto& q : queues_) {
    if (!q.empty()) {
      active_ = std::move(q.front());
      q.pop_front();
      return;
    }
  }
}

void FramedConnection::drain_eof() {
  if (transport_ == nullptr || !transport_->is_open()) {
    close_immediately();
    return;
  }
  constexpr std::size_t kMaxDiscardPerPoll = std::size_t{64} * 1024;
  std::array<std::uint8_t, 1024> discard{};
  std::size_t drained = 0;
  while (drained < kMaxDiscardPerPoll) {
    const auto n = transport_->receive(discard);
    if (!n) {
      // Peer sent EOF (Errc::Closed) or connection broke; safe to close now.
      close_immediately();
      return;
    }
    if (*n == 0) {
      return;
    }
    drained += *n;
  }
}

mf3::core::Result<void> FramedConnection::flush(std::optional<std::uint64_t> now_ms) {
  if (close_state_ == CloseState::Closed || transport_ == nullptr || !transport_->is_open()) {
    close_state_ = CloseState::Closed;
    return mf3::core::fail(mf3::core::Errc::Closed);
  }

  if (close_state_ == CloseState::Open || close_state_ == CloseState::DrainingWrites) {
    for (;;) {
      load_next_active();
      if (active_offset_ >= active_.size()) {
        break;
      }
      const auto remaining = std::span<const std::uint8_t>(active_).subspan(active_offset_);
      const auto written = transport_->send(remaining);
      if (!written) {
        close_immediately();
        return mf3::core::fail(written.error());
      }
      if (*written == 0) {
        break;  // transport backpressure; retry on next flush
      }
      active_offset_ += *written;
      if (queued_bytes_ >= *written) {
        queued_bytes_ -= *written;
      } else {
        queued_bytes_ = 0;
      }
    }

    if (close_state_ == CloseState::DrainingWrites && !has_pending_writes()) {
      transport_->shutdown_write();
      close_state_ = CloseState::AwaitingEof;
      eof_wait_started_ms_ = now_ms;
      eof_wait_started_steady_ = std::chrono::steady_clock::now();
    }
  }

  if (close_state_ == CloseState::AwaitingEof) {
    drain_eof();
    if (close_state_ == CloseState::AwaitingEof) {
      if (now_ms.has_value()) {
        const std::uint64_t t = *now_ms;
        if (!eof_wait_started_ms_.has_value()) {
          eof_wait_started_ms_ = t;
        }
        const std::uint64_t started = *eof_wait_started_ms_;
        if (t >= started && t - started >= eof_timeout_ms_) {
          close_immediately();
        }
      } else if (eof_wait_started_steady_.has_value()) {
        const auto elapsed = std::chrono::steady_clock::now() - *eof_wait_started_steady_;
        if (elapsed >= std::chrono::milliseconds(eof_timeout_ms_)) {
          close_immediately();
        }
      }
    }
  }
  return {};
}

mf3::core::Result<void> FramedConnection::pump_incoming(std::size_t max_bytes) {
  if (peer_closed_ || close_state_ == CloseState::AwaitingEof ||
      close_state_ == CloseState::Closed) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (transport_ == nullptr || !transport_->is_open()) {
    peer_closed_ = true;
    return mf3::core::fail(mf3::core::Errc::Closed);
  }

  constexpr std::size_t kReadBufSize = 65536;
  std::array<std::uint8_t, kReadBufSize> buf{};
  std::size_t total_read = 0;
  while (total_read < max_bytes) {
    const std::size_t want = std::min(buf.size(), max_bytes - total_read);
    const auto n = transport_->receive(std::span<std::uint8_t>(buf).first(want));
    if (!n) {
      if (n.error() == mf3::core::Errc::Closed) {
        peer_closed_ = true;
      }
      return mf3::core::fail(n.error());
    }
    if (*n == 0) {
      break;
    }
    decoder_.feed(std::span<const std::uint8_t>(buf).first(*n));
    total_read += *n;
  }
  return {};
}

void FramedConnection::close_gracefully(std::optional<std::uint64_t> now_ms,
                                        std::uint64_t eof_timeout_ms) {
  if (close_state_ != CloseState::Open) {
    return;
  }
  close_state_ = CloseState::DrainingWrites;
  eof_timeout_ms_ = eof_timeout_ms;
  (void)flush(now_ms);
}

void FramedConnection::close_immediately() noexcept {
  close_state_ = CloseState::Closed;
  active_.clear();
  active_offset_ = 0;
  for (auto& q : queues_) {
    q.clear();
  }
  queued_bytes_ = 0;
  if (transport_ != nullptr) {
    transport_->close();
  }
}

bool FramedConnection::has_pending_writes() const noexcept {
  if (active_offset_ < active_.size()) {
    return true;
  }
  return std::ranges::any_of(queues_, [](const auto& q) { return !q.empty(); });
}

}  // namespace mf3::net
