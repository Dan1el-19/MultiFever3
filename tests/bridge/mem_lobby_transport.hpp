#pragma once

// The lobby's sockets on one InMemoryNetwork (tests of NetMenuLobby and of the hand-over of its
// session to SyncRuntime): a listener and connections shared by every adapter of a test.

#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string_view>

#include "mf3/bridge/menu_lobby_net.hpp"
#include "mf3/net/memory_transport.hpp"

namespace mf3::bridge::test {

// A listener and connections on one InMemoryNetwork, shared by every adapter of a test.
struct MemNet {
  mf3::net::InMemoryNetwork net;
  std::deque<std::unique_ptr<mf3::core::ITransport>> pending;
  std::optional<std::uint16_t> listening;
  bool refuse_bind = false;
};

class MemTransport final : public mf3::bridge::ILobbyTransport {
 public:
  explicit MemTransport(MemNet& net) : net_(net) {}

  mf3::core::Result<void> listen(std::uint16_t port) override {
    if (net_.refuse_bind) {
      return mf3::core::fail(mf3::core::Errc::Closed);
    }
    net_.listening = port == 0 ? std::uint16_t{41000} : port;
    owns_listener_ = true;
    return {};
  }
  std::optional<std::unique_ptr<mf3::core::ITransport>> accept() override {
    if (net_.pending.empty()) {
      return std::nullopt;
    }
    auto s = std::move(net_.pending.front());
    net_.pending.pop_front();
    return s;
  }
  std::uint16_t local_port() const override {
    return owns_listener_ ? net_.listening.value_or(0) : std::uint16_t{0};
  }
  void close_listener() override {
    if (owns_listener_) {
      net_.listening.reset();
      owns_listener_ = false;
    }
  }
  mf3::core::Result<std::unique_ptr<mf3::core::ITransport>> connect(std::string_view /*address*/,
                                                                    std::uint16_t port) override {
    if (net_.listening != port) {
      return mf3::core::fail(mf3::core::Errc::Closed);
    }
    auto [c, h] = net_.net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});
    net_.pending.push_back(std::move(h));
    return std::unique_ptr<mf3::core::ITransport>(std::move(c));
  }

 private:
  MemNet& net_;
  bool owns_listener_ = false;
};

}  // namespace mf3::bridge::test
