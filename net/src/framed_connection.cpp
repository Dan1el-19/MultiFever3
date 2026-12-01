#include "mf3/net/framed_connection.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace mf3::net {

FramedConnection::FramedConnection(std::unique_ptr<mf3::core::ITransport> transport,
                                   mf3::core::FrameLimits limits)
    : transport_(std::move(transport)), decoder_(limits) {}

mf3::core::Result<void> FramedConnection::enqueue_frame(Priority priority, mf3::core::Bytes frame) {
  if (closing_ || transport_ == nullptr || !transport_->is_open()) {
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

mf3::core::Result<void> FramedConnection::flush() {
  if (transport_ == nullptr || !transport_->is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }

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

  if (closing_ && !has_pending_writes()) {
    transport_->close();
  }
  return {};
}

mf3::core::Result<void> FramedConnection::pump_incoming() {
  if (peer_closed_) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (transport_ == nullptr || !transport_->is_open()) {
    peer_closed_ = true;
    return mf3::core::fail(mf3::core::Errc::Closed);
  }

  std::array<std::uint8_t, 4096> buf{};
  for (;;) {
    const auto n = transport_->receive(buf);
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
  }
  return {};
}

void FramedConnection::close_gracefully() {
  if (closing_) {
    return;
  }
  closing_ = true;
  (void)flush();
}

void FramedConnection::close_immediately() noexcept {
  closing_ = true;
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
