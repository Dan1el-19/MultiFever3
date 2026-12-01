#include "mf3/net/tcp_transport.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <limits>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mf3::net {
namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
inline constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;

struct WsaInit {
  bool ok = false;
  WsaInit() noexcept {
    WSADATA wsa{};
    ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
  }
  ~WsaInit() {
    if (ok) {
      WSACleanup();
    }
  }
  WsaInit(const WsaInit&) = delete;
  WsaInit& operator=(const WsaInit&) = delete;
};

bool ensure_sockets_initialized() noexcept {
  static const WsaInit kWsa;
  return kWsa.ok;
}

void close_native(NativeSocket s) noexcept {
  if (s != kInvalidSocket) {
    closesocket(s);
  }
}

bool set_nonblocking(NativeSocket s) noexcept {
  u_long mode = 1;
  return ioctlsocket(s, FIONBIO, &mode) == 0;
}

bool set_tcp_nodelay(NativeSocket s) noexcept {
  const int flag = 1;
  return setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&flag),
                    static_cast<int>(sizeof(flag))) == 0;
}

bool get_tcp_nodelay(NativeSocket s) noexcept {
  int flag = 0;
  int len = static_cast<int>(sizeof(flag));
  if (getsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&flag), &len) != 0) {
    return false;
  }
  return flag != 0;
}

bool last_error_would_block() noexcept {
  const int err = WSAGetLastError();
  return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
}
#else
using NativeSocket = int;
inline constexpr NativeSocket kInvalidSocket = -1;

bool ensure_sockets_initialized() noexcept { return true; }

void close_native(NativeSocket s) noexcept {
  if (s != kInvalidSocket) {
    ::close(s);
  }
}

bool set_nonblocking(NativeSocket s) noexcept {
  const int flags = ::fcntl(s, F_GETFL, 0);
  if (flags < 0) {
    return false;
  }
  const int updated =
      static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK));
  return ::fcntl(s, F_SETFL, updated) == 0;
}

bool set_tcp_nodelay(NativeSocket s) noexcept {
  const int flag = 1;
  return ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag)) == 0;
}

bool get_tcp_nodelay(NativeSocket s) noexcept {
  int flag = 0;
  socklen_t len = sizeof(flag);
  if (::getsockopt(s, IPPROTO_TCP, TCP_NODELAY, &flag, &len) != 0) {
    return false;
  }
  return flag != 0;
}

bool last_error_would_block() noexcept {
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
}
#endif

struct AddrInfoDeleter {
  void operator()(addrinfo* p) const noexcept {
    if (p != nullptr) {
      freeaddrinfo(p);
    }
  }
};

using AddrInfoPtr = std::unique_ptr<addrinfo, AddrInfoDeleter>;

AddrInfoPtr resolve_addr(std::string_view host, std::uint16_t port, bool passive) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  if (passive) {
    hints.ai_flags = AI_PASSIVE;
  }

  const std::string host_str(host);
  const std::string port_str = std::to_string(port);
  addrinfo* raw = nullptr;
  const char* node = host_str.empty() ? nullptr : host_str.c_str();
  if (getaddrinfo(node, port_str.c_str(), &hints, &raw) != 0) {
    return nullptr;
  }
  return AddrInfoPtr(raw);
}

}  // namespace

// ---- TcpStream -------------------------------------------------------------

struct TcpStream::Impl {
  NativeSocket sock = kInvalidSocket;

  Impl() = default;
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;
  ~Impl() { close_native(sock); }
};

TcpStream::TcpStream(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

TcpStream::~TcpStream() = default;

mf3::core::Result<std::unique_ptr<TcpStream>> TcpStream::connect(std::string_view host,
                                                                 std::uint16_t port) {
  if (!ensure_sockets_initialized()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const AddrInfoPtr addrs = resolve_addr(host, port, false);
  if (!addrs) {
    return mf3::core::fail(mf3::core::Errc::BadValue);
  }

  for (const addrinfo* ai = addrs.get(); ai != nullptr; ai = ai->ai_next) {
    const NativeSocket s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == kInvalidSocket) {
      continue;
    }
    if (!set_tcp_nodelay(s)) {
      close_native(s);
      continue;
    }
#ifdef _WIN32
    const int addr_len = static_cast<int>(ai->ai_addrlen);
#else
    const socklen_t addr_len = ai->ai_addrlen;
#endif
    if (::connect(s, ai->ai_addr, addr_len) != 0) {
      close_native(s);
      continue;
    }
    if (!set_nonblocking(s)) {
      close_native(s);
      continue;
    }
    auto impl = std::make_unique<Impl>();
    impl->sock = s;
    return std::unique_ptr<TcpStream>(new TcpStream(std::move(impl)));
  }

  return mf3::core::fail(mf3::core::Errc::Closed);
}

mf3::core::Result<std::size_t> TcpStream::send(std::span<const std::uint8_t> data) {
  if (!is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (data.empty()) {
    return std::size_t{0};
  }

  const std::size_t clamped =
      std::min<std::size_t>(data.size(), static_cast<std::size_t>(std::numeric_limits<int>::max()));
#ifdef _WIN32
  const int n =
      ::send(impl_->sock, reinterpret_cast<const char*>(data.data()), static_cast<int>(clamped), 0);
#else
  const ssize_t n =
      ::send(impl_->sock, reinterpret_cast<const char*>(data.data()), clamped, MSG_NOSIGNAL);
#endif
  if (n < 0) {
    if (last_error_would_block()) {
      return std::size_t{0};
    }
    close();
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  return static_cast<std::size_t>(n);
}

mf3::core::Result<std::size_t> TcpStream::receive(std::span<std::uint8_t> buffer) {
  if (!is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (buffer.empty()) {
    return std::size_t{0};
  }

  const std::size_t clamped = std::min<std::size_t>(
      buffer.size(), static_cast<std::size_t>(std::numeric_limits<int>::max()));
#ifdef _WIN32
  const int n =
      ::recv(impl_->sock, reinterpret_cast<char*>(buffer.data()), static_cast<int>(clamped), 0);
#else
  const ssize_t n = ::recv(impl_->sock, reinterpret_cast<char*>(buffer.data()), clamped, 0);
#endif
  if (n > 0) {
    return static_cast<std::size_t>(n);
  }
  if (n == 0) {
    close();
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (last_error_would_block()) {
    return std::size_t{0};
  }
  close();
  return mf3::core::fail(mf3::core::Errc::Closed);
}

bool TcpStream::is_open() const noexcept {
  return impl_ != nullptr && impl_->sock != kInvalidSocket;
}

void TcpStream::close() noexcept {
  if (impl_ != nullptr && impl_->sock != kInvalidSocket) {
    close_native(impl_->sock);
    impl_->sock = kInvalidSocket;
  }
}

bool TcpStream::tcp_nodelay_enabled() const noexcept {
  return is_open() && get_tcp_nodelay(impl_->sock);
}

// ---- TcpListener -----------------------------------------------------------

struct TcpListener::Impl {
  NativeSocket sock = kInvalidSocket;
  std::uint16_t port = 0;

  Impl() = default;
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;
  ~Impl() { close_native(sock); }
};

TcpListener::TcpListener(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl)) {}

TcpListener::~TcpListener() = default;

mf3::core::Result<std::unique_ptr<TcpListener>> TcpListener::bind(std::string_view bind_address,
                                                                  std::uint16_t port) {
  if (!ensure_sockets_initialized()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const AddrInfoPtr addrs = resolve_addr(bind_address, port, true);
  if (!addrs) {
    return mf3::core::fail(mf3::core::Errc::BadValue);
  }

  for (const addrinfo* ai = addrs.get(); ai != nullptr; ai = ai->ai_next) {
    const NativeSocket s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == kInvalidSocket) {
      continue;
    }
    const int reuse = 1;
#ifdef _WIN32
    (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                     static_cast<int>(sizeof(reuse)));
#else
    (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif
#ifdef _WIN32
    const int addr_len = static_cast<int>(ai->ai_addrlen);
#else
    const socklen_t addr_len = ai->ai_addrlen;
#endif
    if (::bind(s, ai->ai_addr, addr_len) != 0 || ::listen(s, SOMAXCONN) != 0 ||
        !set_nonblocking(s)) {
      close_native(s);
      continue;
    }

    sockaddr_storage bound{};
#ifdef _WIN32
    int bound_len = static_cast<int>(sizeof(bound));
#else
    socklen_t bound_len = sizeof(bound);
#endif
    std::uint16_t actual_port = port;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
      if (bound.ss_family == AF_INET) {
        const auto* sa = reinterpret_cast<const sockaddr_in*>(&bound);
        actual_port = ntohs(sa->sin_port);
      } else if (bound.ss_family == AF_INET6) {
        const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(&bound);
        actual_port = ntohs(sa6->sin6_port);
      }
    }

    auto impl = std::make_unique<Impl>();
    impl->sock = s;
    impl->port = actual_port;
    return std::unique_ptr<TcpListener>(new TcpListener(std::move(impl)));
  }

  return mf3::core::fail(mf3::core::Errc::Closed);
}

mf3::core::Result<std::optional<std::unique_ptr<TcpStream>>> TcpListener::accept() {
  if (!is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const NativeSocket client = ::accept(impl_->sock, nullptr, nullptr);
  if (client == kInvalidSocket) {
    if (last_error_would_block()) {
      return std::optional<std::unique_ptr<TcpStream>>(std::nullopt);
    }
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (!set_tcp_nodelay(client) || !set_nonblocking(client)) {
    close_native(client);
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  auto stream_impl = std::make_unique<TcpStream::Impl>();
  stream_impl->sock = client;
  return std::optional<std::unique_ptr<TcpStream>>(
      std::unique_ptr<TcpStream>(new TcpStream(std::move(stream_impl))));
}

std::uint16_t TcpListener::local_port() const noexcept {
  return impl_ != nullptr ? impl_->port : 0;
}

bool TcpListener::is_open() const noexcept {
  return impl_ != nullptr && impl_->sock != kInvalidSocket;
}

void TcpListener::close() noexcept {
  if (impl_ != nullptr && impl_->sock != kInvalidSocket) {
    close_native(impl_->sock);
    impl_->sock = kInvalidSocket;
  }
}

}  // namespace mf3::net
