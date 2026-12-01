#pragma once

#include <algorithm>
#include <deque>
#include <memory>
#include <utility>

#include "mf3/core/net/transport.hpp"

namespace mf3::test {

// In-memory ITransport pair for tests. `max_send` / `max_receive` force partial
// writes and reads so that framing code sees realistic fragmentation.
class LoopbackTransport final : public mf3::core::ITransport {
 public:
  static std::pair<std::unique_ptr<LoopbackTransport>, std::unique_ptr<LoopbackTransport>>
  make_pair() {
    auto a = std::unique_ptr<LoopbackTransport>(new LoopbackTransport());
    auto b = std::unique_ptr<LoopbackTransport>(new LoopbackTransport());
    a->peer_ = b.get();
    b->peer_ = a.get();
    return {std::move(a), std::move(b)};
  }

  std::size_t max_send = static_cast<std::size_t>(-1);
  std::size_t max_receive = static_cast<std::size_t>(-1);

  mf3::core::Result<std::size_t> send(std::span<const std::uint8_t> data) override {
    if (!open_ || peer_ == nullptr || !peer_->open_) {
      return mf3::core::fail(mf3::core::Errc::Closed);
    }
    const std::size_t n = std::min(data.size(), max_send);
    peer_->inbox_.insert(peer_->inbox_.end(), data.begin(),
                         data.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
  }

  mf3::core::Result<std::size_t> receive(std::span<std::uint8_t> buffer) override {
    if (inbox_.empty()) {
      return (peer_ == nullptr || !peer_->open_)
                 ? mf3::core::Result<std::size_t>(mf3::core::fail(mf3::core::Errc::Closed))
                 : mf3::core::Result<std::size_t>(std::size_t{0});
    }
    const std::size_t n = std::min({buffer.size(), inbox_.size(), max_receive});
    for (std::size_t i = 0; i < n; ++i) {
      buffer[i] = inbox_.front();
      inbox_.pop_front();
    }
    return n;
  }

  [[nodiscard]] bool is_open() const noexcept override { return open_; }
  void close() noexcept override { open_ = false; }

 private:
  LoopbackTransport() = default;

  LoopbackTransport* peer_ = nullptr;
  bool open_ = true;
  std::deque<std::uint8_t> inbox_;
};

}  // namespace mf3::test
