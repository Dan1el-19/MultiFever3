#pragma once

// Non-blocking TCP stream & listener implementing mf3::core::ITransport over
// WinSock2 (Windows) or BSD sockets (POSIX). No OS headers leak into callers.
// Every socket is configured with TCP_NODELAY = 1 and non-blocking I/O.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "mf3/core/net/transport.hpp"
#include "mf3/core/types.hpp"

namespace mf3::net {

class TcpStream final : public mf3::core::ITransport {
 public:
  struct Impl;

  ~TcpStream() override;
  TcpStream(const TcpStream&) = delete;
  TcpStream& operator=(const TcpStream&) = delete;
  TcpStream(TcpStream&&) = delete;
  TcpStream& operator=(TcpStream&&) = delete;

  // Opens a TCP connection to `host:port` (IPv4 or IPv6), sets TCP_NODELAY = 1
  // and switches the socket to non-blocking mode.
  [[nodiscard]] static mf3::core::Result<std::unique_ptr<TcpStream>> connect(std::string_view host,
                                                                             std::uint16_t port);

  [[nodiscard]] mf3::core::Result<std::size_t> send(std::span<const std::uint8_t> data) override;
  [[nodiscard]] mf3::core::Result<std::size_t> receive(std::span<std::uint8_t> buffer) override;
  [[nodiscard]] bool is_open() const noexcept override;
  void close() noexcept override;

  // Checks SO_ERROR / TCP_NODELAY state (primarily for diagnostics and tests).
  [[nodiscard]] bool tcp_nodelay_enabled() const noexcept;

 private:
  friend class TcpListener;
  explicit TcpStream(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

class TcpListener {
 public:
  struct Impl;

  ~TcpListener();
  TcpListener(const TcpListener&) = delete;
  TcpListener& operator=(const TcpListener&) = delete;
  TcpListener(TcpListener&&) = delete;
  TcpListener& operator=(TcpListener&&) = delete;

  // Binds and listens on `bind_address:port` (e.g. "127.0.0.1" or "::1";
  // port 0 asks the OS for an ephemeral port).
  [[nodiscard]] static mf3::core::Result<std::unique_ptr<TcpListener>> bind(
      std::string_view bind_address, std::uint16_t port);

  // Non-blocking accept. Returns nullopt when no client is pending.
  [[nodiscard]] mf3::core::Result<std::optional<std::unique_ptr<TcpStream>>> accept();

  [[nodiscard]] std::uint16_t local_port() const noexcept;
  [[nodiscard]] bool is_open() const noexcept;
  void close() noexcept;

 private:
  explicit TcpListener(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
};

}  // namespace mf3::net
