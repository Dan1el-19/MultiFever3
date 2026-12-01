#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "mf3/net/types.hpp"

namespace mf3::net {

struct PeerStats {
  std::uint32_t rtt_ms = 0;
  std::uint64_t bytes_sent = 0;
  std::uint64_t bytes_received = 0;
  std::size_t queued_bytes = 0;

  friend bool operator==(const PeerStats&, const PeerStats&) = default;
};

struct PeerConnected {
  PeerId peer = kInvalidPeer;

  friend bool operator==(const PeerConnected&, const PeerConnected&) = default;
};

struct PeerDisconnected {
  PeerId peer = kInvalidPeer;
  std::uint16_t reason_code = 0;

  friend bool operator==(const PeerDisconnected&, const PeerDisconnected&) = default;
};

struct MessageReceived {
  PeerId peer = kInvalidPeer;
  Channel channel = Channel::Control;
  Bytes payload;

  friend bool operator==(const MessageReceived&, const MessageReceived&) = default;
};

using TransportEvent = std::variant<PeerConnected, PeerDisconnected, MessageReceived>;

// Transport-agnostic, message- and event-oriented network interface.
// Concrete adapters (WinSock2/BSD TCP + framing, ENet, GameNetworkingSockets,
// MsQuic, or InMemoryEndpoint for tests) sit behind this boundary without
// leaking library or OS headers into lockstep session logic.
class ITransport {
 public:
  ITransport() = default;
  ITransport(const ITransport&) = delete;
  ITransport& operator=(const ITransport&) = delete;
  ITransport(ITransport&&) = delete;
  ITransport& operator=(ITransport&&) = delete;
  virtual ~ITransport() = default;

  // Enqueues one complete message for delivery to `peer` on `channel`.
  [[nodiscard]] virtual Result<void> send(PeerId peer, Channel channel, DeliveryMode mode,
                                          std::span<const std::uint8_t> payload) = 0;

  // Requests closing the connection to `peer`.
  virtual void disconnect(PeerId peer, std::uint16_t reason_code = 0) = 0;

  // Appends newly arrived transport events to `out` (non-blocking).
  virtual void poll(std::vector<TransportEvent>& out) = 0;

  [[nodiscard]] virtual std::optional<PeerStats> peer_stats(PeerId peer) const noexcept = 0;
  [[nodiscard]] virtual bool is_connected(PeerId peer) const noexcept = 0;
};

}  // namespace mf3::net
