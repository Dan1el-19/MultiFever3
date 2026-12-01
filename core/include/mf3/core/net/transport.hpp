#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

// One non-blocking, ordered, reliable byte stream (a single TCP connection).
// Implementations: WinSock2/BSD sockets (TcpStream) and InMemoryStream in net/,
// plus LoopbackTransport in tests/support/.
class ITransport {
 public:
  ITransport() = default;
  ITransport(const ITransport&) = delete;
  ITransport& operator=(const ITransport&) = delete;
  ITransport(ITransport&&) = delete;
  ITransport& operator=(ITransport&&) = delete;
  virtual ~ITransport() = default;

  // Returns the number of bytes accepted (possibly fewer than data.size()).
  [[nodiscard]] virtual Result<std::size_t> send(std::span<const std::uint8_t> data) = 0;

  // Returns the number of bytes written to `buffer`; 0 means no data right now.
  // Errc::Closed once the peer has closed and everything was read.
  [[nodiscard]] virtual Result<std::size_t> receive(std::span<std::uint8_t> buffer) = 0;

  // Half-closes the write side (TCP FIN via shutdown(SD_SEND / SHUT_WR)) while
  // keeping receive() open to drain incoming bytes until the peer sends EOF.
  // Minimal test doubles default to full close().
  virtual void shutdown_write() noexcept { close(); }

  [[nodiscard]] virtual bool is_open() const noexcept = 0;
  virtual void close() noexcept = 0;
};

}  // namespace mf3::core
