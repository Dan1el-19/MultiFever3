#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "mf3/net/transport.hpp"
#include "mf3/net/types.hpp"

namespace mf3::net {

struct LinkConfig {
  // Simulated one-way latency in milliseconds.
  TimeMs one_way_latency_ms = 0;
  // Deterministically drops every N-th Unreliable packet (0 = never drop).
  // ReliableOrdered packets are never dropped.
  std::uint32_t drop_unreliable_every = 0;
  // Maximum accepted single message size.
  std::size_t max_message_bytes = std::size_t{1024} * 1024;
};

class InMemoryNetwork;

// One peer endpoint inside an InMemoryNetwork. Safe to destroy in any order
// relative to the network and other endpoints.
class InMemoryEndpoint final : public ITransport {
 public:
  struct State;

  ~InMemoryEndpoint() override;
  InMemoryEndpoint(const InMemoryEndpoint&) = delete;
  InMemoryEndpoint& operator=(const InMemoryEndpoint&) = delete;
  InMemoryEndpoint(InMemoryEndpoint&&) = delete;
  InMemoryEndpoint& operator=(InMemoryEndpoint&&) = delete;

  [[nodiscard]] Result<void> send(PeerId peer, Channel channel, DeliveryMode mode,
                                  std::span<const std::uint8_t> payload) override;
  void disconnect(PeerId peer, std::uint16_t reason_code = 0) override;
  void poll(std::vector<TransportEvent>& out) override;
  [[nodiscard]] std::optional<PeerStats> peer_stats(PeerId peer) const noexcept override;
  [[nodiscard]] bool is_connected(PeerId peer) const noexcept override;

  [[nodiscard]] std::uint32_t endpoint_id() const noexcept { return id_; }

 private:
  friend class InMemoryNetwork;
  InMemoryEndpoint(std::shared_ptr<State> state, std::uint32_t id) noexcept;

  std::shared_ptr<State> state_;
  std::uint32_t id_ = 0;
};

// Deterministic in-memory packet router for multi-peer tests. Maintains a
// virtual clock and delivers messages in FIFO order per (peer, channel) once
// `now_ms >= sent_at + one_way_latency_ms`.
class InMemoryNetwork {
 public:
  InMemoryNetwork();
  ~InMemoryNetwork();
  InMemoryNetwork(const InMemoryNetwork&) = delete;
  InMemoryNetwork& operator=(const InMemoryNetwork&) = delete;
  InMemoryNetwork(InMemoryNetwork&&) = delete;
  InMemoryNetwork& operator=(InMemoryNetwork&&) = delete;

  [[nodiscard]] std::unique_ptr<InMemoryEndpoint> create_endpoint();

  // Connects `a` and `b`. Returns {peer_id_seen_by_a, peer_id_seen_by_b}.
  // Enqueues PeerConnected on both endpoints immediately at `now_ms()`.
  [[nodiscard]] std::pair<PeerId, PeerId> connect(InMemoryEndpoint& a, InMemoryEndpoint& b,
                                                  LinkConfig cfg = {});

  // Updates link characteristics for the bidirectional link identified by
  // `(endpoint, peer_id)`.
  void set_link_config(const InMemoryEndpoint& endpoint, PeerId peer, LinkConfig cfg);

  // Simulates an abrupt network drop without waiting for a protocol Disconnect.
  void drop_link(const InMemoryEndpoint& endpoint, PeerId peer, std::uint16_t reason_code = 0);

  // Advances virtual time and delivers all packets/disconnects whose delivery
  // timestamp is <= now_ms. Never moves time backwards.
  void advance_to(TimeMs now_ms);
  void advance_by(TimeMs delta_ms);

  [[nodiscard]] TimeMs now_ms() const noexcept;
  [[nodiscard]] std::size_t in_flight_count() const noexcept;

 private:
  std::shared_ptr<InMemoryEndpoint::State> state_;
};

}  // namespace mf3::net
