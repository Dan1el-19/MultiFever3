#pragma once

// Deterministic in-memory byte-stream transport implementing mf3::core::ITransport.
// Supports simulated one-way latency, partial send/receive fragmentation, and
// abrupt link drops while sharing the exact same ITransport contract as TcpStream.

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <utility>

#include "mf3/core/net/transport.hpp"
#include "mf3/core/types.hpp"

namespace mf3::net {

using TimeMs = std::uint64_t;

struct LinkConfig {
  TimeMs one_way_latency_ms = 0;
  std::size_t max_send_bytes = std::numeric_limits<std::size_t>::max();
  std::size_t max_receive_bytes = std::numeric_limits<std::size_t>::max();
};

class InMemoryNetwork;

class InMemoryStream final : public mf3::core::ITransport {
 public:
  struct State;

  ~InMemoryStream() override;
  InMemoryStream(const InMemoryStream&) = delete;
  InMemoryStream& operator=(const InMemoryStream&) = delete;
  InMemoryStream(InMemoryStream&&) = delete;
  InMemoryStream& operator=(InMemoryStream&&) = delete;

  [[nodiscard]] mf3::core::Result<std::size_t> send(std::span<const std::uint8_t> data) override;
  [[nodiscard]] mf3::core::Result<std::size_t> receive(std::span<std::uint8_t> buffer) override;
  void shutdown_write() noexcept override;
  [[nodiscard]] bool is_open() const noexcept override;
  void close() noexcept override;

  [[nodiscard]] std::uint64_t bytes_sent() const noexcept;
  [[nodiscard]] std::uint64_t bytes_received() const noexcept;
  [[nodiscard]] std::uint32_t stream_id() const noexcept { return id_; }

 private:
  friend class InMemoryNetwork;
  InMemoryStream(std::shared_ptr<State> state, std::uint32_t id) noexcept;

  std::shared_ptr<State> state_;
  std::uint32_t id_ = 0;
};

class InMemoryNetwork {
 public:
  InMemoryNetwork();
  ~InMemoryNetwork();
  InMemoryNetwork(const InMemoryNetwork&) = delete;
  InMemoryNetwork& operator=(const InMemoryNetwork&) = delete;
  InMemoryNetwork(InMemoryNetwork&&) = delete;
  InMemoryNetwork& operator=(InMemoryNetwork&&) = delete;

  // Creates a connected bidirectional pair of byte streams.
  [[nodiscard]] std::pair<std::unique_ptr<InMemoryStream>, std::unique_ptr<InMemoryStream>>
  create_link(LinkConfig cfg = {});

  // Updates link parameters on both sides of the link containing `stream`.
  void set_link_config(const InMemoryStream& stream, LinkConfig cfg);

  // Simulates an abrupt network outage (discards in-flight bytes and closes both sides).
  void drop_link(const InMemoryStream& stream);

  // Advances the virtual clock and delivers all bytes/EOF whose delivery time <= now_ms.
  void advance_to(TimeMs now_ms);
  void advance_by(TimeMs delta_ms);

  [[nodiscard]] TimeMs now_ms() const noexcept;
  [[nodiscard]] std::size_t in_flight_chunks() const noexcept;

 private:
  std::shared_ptr<InMemoryStream::State> state_;
};

}  // namespace mf3::net
