#include "mf3/net/tcp_transport.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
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
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mf3::net {
namespace {

std::string_view strip_brackets(std::string_view host) noexcept {
  if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
    host.remove_prefix(1);
    host.remove_suffix(1);
  }
  return host;
}

bool is_wildcard_dual_stack(std::string_view addr) noexcept {
  return addr.empty() || addr == "::" || addr == "[::]";
}

#ifdef _WIN32
using NativeSocket = SOCKET;
using SockLen = int;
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

void shutdown_write_native(NativeSocket s) noexcept {
  if (s != kInvalidSocket) {
    (void)::shutdown(s, SD_SEND);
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

void set_reuse_addr(NativeSocket s) noexcept {
  const int reuse = 1;
  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
                   static_cast<int>(sizeof(reuse)));
}

bool set_ipv6_v6only_off(NativeSocket s) noexcept {
  const int v6only = 0;
  return setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only),
                    static_cast<int>(sizeof(v6only))) == 0;
}

int last_socket_error() noexcept { return WSAGetLastError(); }

bool is_would_block(int err) noexcept { return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS; }

bool is_connect_in_progress(int err) noexcept {
  return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY;
}

bool is_listener_fatal_accept_error(int err) noexcept {
  return err == WSAENOTSOCK || err == WSAEINVAL || err == WSANOTINITIALISED;
}

bool is_resource_exhausted_error(int err) noexcept { return err == WSAEMFILE || err == WSAENOBUFS; }

// On Windows, select(writefds, exceptfds) reliably reports both connect
// completion and connection refusal (avoiding the historical WSAPoll POLLERR
// quirk on pre-2004 Windows builds) and has no FD_SETSIZE limit for 1 socket.
bool wait_for_connect(NativeSocket s, std::chrono::steady_clock::time_point deadline) noexcept {
  const auto now = std::chrono::steady_clock::now();
  const auto rem_ms =
      now < deadline ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()
                     : 0LL;
  fd_set wfds{};
  fd_set efds{};
  FD_ZERO(&wfds);
  FD_ZERO(&efds);
  FD_SET(s, &wfds);
  FD_SET(s, &efds);
  timeval tv{};
  tv.tv_sec = static_cast<long>(rem_ms / 1000LL);
  tv.tv_usec = static_cast<long>((rem_ms % 1000LL) * 1000LL);
  const int rc = ::select(0, nullptr, &wfds, &efds, &tv);
  if (rc <= 0 || FD_ISSET(s, &efds) != 0 || FD_ISSET(s, &wfds) == 0) {
    return false;
  }
  int so_err = 0;
  int len = static_cast<int>(sizeof(so_err));
  return getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len) == 0 &&
         so_err == 0;
}
#else
using NativeSocket = int;
using SockLen = socklen_t;
inline constexpr NativeSocket kInvalidSocket = -1;

bool ensure_sockets_initialized() noexcept { return true; }

void close_native(NativeSocket s) noexcept {
  if (s != kInvalidSocket) {
    ::close(s);
  }
}

void shutdown_write_native(NativeSocket s) noexcept {
  if (s != kInvalidSocket) {
    (void)::shutdown(s, SHUT_WR);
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

void set_reuse_addr(NativeSocket s) noexcept {
  const int reuse = 1;
  (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
}

bool set_ipv6_v6only_off(NativeSocket s) noexcept {
  const int v6only = 0;
  return ::setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) == 0;
}

int last_socket_error() noexcept { return errno; }

bool is_would_block(int err) noexcept {
  return err == EAGAIN || err == EWOULDBLOCK || err == EINPROGRESS;
}

bool is_connect_in_progress(int err) noexcept { return err == EINPROGRESS || err == EINTR; }

bool is_listener_fatal_accept_error(int err) noexcept {
  return err == EBADF || err == ENOTSOCK || err == EINVAL;
}

bool is_resource_exhausted_error(int err) noexcept {
  return err == EMFILE || err == ENFILE || err == ENOBUFS || err == ENOMEM;
}

bool wait_for_connect(NativeSocket s, std::chrono::steady_clock::time_point deadline) noexcept {
  for (;;) {
    const auto now = std::chrono::steady_clock::now();
    const auto rem_ms =
        now < deadline
            ? std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count()
            : 0LL;
    pollfd pfd{};
    pfd.fd = s;
    pfd.events = POLLOUT;
    const int wait_ms = static_cast<int>(
        std::min<long long>(rem_ms, static_cast<long long>(std::numeric_limits<int>::max())));
    const int rc = ::poll(&pfd, 1, wait_ms);
    if (rc < 0) {
      if (errno == EINTR) {
        if (std::chrono::steady_clock::now() >= deadline) {
          return false;
        }
        continue;
      }
      return false;
    }
    if (rc == 0) {
      return false;
    }
    const unsigned err_mask = static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLHUP) |
                              static_cast<unsigned>(POLLNVAL);
    if ((static_cast<unsigned>(pfd.revents) & err_mask) != 0U) {
      return false;
    }
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    return ::getsockopt(s, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0;
  }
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

  const std::string host_str(strip_brackets(host));
  const std::string port_str = std::to_string(port);
  addrinfo* raw = nullptr;
  const char* node = host_str.empty() ? nullptr : host_str.c_str();
  if (getaddrinfo(node, port_str.c_str(), &hints, &raw) != 0) {
    return nullptr;
  }
  return AddrInfoPtr(raw);
}

std::uint16_t query_local_port(NativeSocket s, std::uint16_t fallback) noexcept {
  sockaddr_storage bound{};
  auto bound_len = static_cast<SockLen>(sizeof(bound));
  if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
    if (bound.ss_family == AF_INET) {
      const auto* sa = reinterpret_cast<const sockaddr_in*>(&bound);
      return ntohs(sa->sin_port);
    }
    if (bound.ss_family == AF_INET6) {
      const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(&bound);
      return ntohs(sa6->sin6_port);
    }
  }
  return fallback;
}

}  // namespace

// ---- TcpStream -------------------------------------------------------------

struct TcpStream::Impl {
  NativeSocket sock = kInvalidSocket;
  bool write_shutdown = false;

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
                                                                 std::uint16_t port,
                                                                 std::uint32_t timeout_ms) {
  if (!ensure_sockets_initialized()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const AddrInfoPtr addrs = resolve_addr(host, port, false);
  if (!addrs) {
    return mf3::core::fail(mf3::core::Errc::BadValue);
  }

  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

  for (const addrinfo* ai = addrs.get(); ai != nullptr; ai = ai->ai_next) {
    const NativeSocket s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == kInvalidSocket) {
      continue;
    }
    if (!set_tcp_nodelay(s) || !set_nonblocking(s)) {
      close_native(s);
      continue;
    }

    const auto addr_len = static_cast<SockLen>(ai->ai_addrlen);
    const int rc = ::connect(s, ai->ai_addr, addr_len);
    bool connected = (rc == 0);
    if (!connected) {
      const int err = last_socket_error();
      if (is_connect_in_progress(err)) {
        connected = wait_for_connect(s, deadline);
      }
    }
    if (!connected) {
      close_native(s);
      if (std::chrono::steady_clock::now() >= deadline) {
        break;
      }
      continue;
    }

    auto impl = std::make_unique<Impl>();
    impl->sock = s;
    return std::unique_ptr<TcpStream>(new TcpStream(std::move(impl)));
  }

  return mf3::core::fail(mf3::core::Errc::Closed);
}

mf3::core::Result<std::size_t> TcpStream::send(std::span<const std::uint8_t> data) {
  if (!is_open() || impl_->write_shutdown) {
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
    if (is_would_block(last_socket_error())) {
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
  if (is_would_block(last_socket_error())) {
    return std::size_t{0};
  }
  close();
  return mf3::core::fail(mf3::core::Errc::Closed);
}

void TcpStream::shutdown_write() noexcept {
  if (impl_ != nullptr && impl_->sock != kInvalidSocket && !impl_->write_shutdown) {
    impl_->write_shutdown = true;
    shutdown_write_native(impl_->sock);
  }
}

bool TcpStream::is_open() const noexcept {
  return impl_ != nullptr && impl_->sock != kInvalidSocket;
}

void TcpStream::close() noexcept {
  if (impl_ != nullptr && impl_->sock != kInvalidSocket) {
    close_native(impl_->sock);
    impl_->sock = kInvalidSocket;
    impl_->write_shutdown = true;
  }
}

bool TcpStream::tcp_nodelay_enabled() const noexcept {
  return is_open() && get_tcp_nodelay(impl_->sock);
}

// ---- TcpListener -----------------------------------------------------------

struct TcpListener::Impl {
  NativeSocket sock = kInvalidSocket;
  std::uint16_t port = 0;
  bool dual_stack = false;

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

  const auto finish_listener = [port](NativeSocket s, bool dual_stack) {
    auto impl = std::make_unique<Impl>();
    impl->sock = s;
    impl->port = query_local_port(s, port);
    impl->dual_stack = dual_stack;
    return std::unique_ptr<TcpListener>(new TcpListener(std::move(impl)));
  };

  if (is_wildcard_dual_stack(bind_address)) {
    // 1. Prefer dual-stack IPv6 on [::] with IPV6_V6ONLY = 0.
    const NativeSocket s6 = ::socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (s6 != kInvalidSocket) {
      set_reuse_addr(s6);
      sockaddr_in6 addr6{};
      addr6.sin6_family = AF_INET6;
      addr6.sin6_port = htons(port);
      if (set_ipv6_v6only_off(s6) &&
          ::bind(s6, reinterpret_cast<const sockaddr*>(&addr6),
                 static_cast<SockLen>(sizeof(addr6))) == 0 &&
          ::listen(s6, SOMAXCONN) == 0 && set_nonblocking(s6)) {
        return finish_listener(s6, true);
      }
      close_native(s6);
    }

    // 2. Fall back to IPv4 wildcard (0.0.0.0) if dual-stack IPv6 is unavailable.
    const NativeSocket s4 = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s4 != kInvalidSocket) {
      set_reuse_addr(s4);
      sockaddr_in addr4{};
      addr4.sin_family = AF_INET;
      addr4.sin_addr.s_addr = htonl(INADDR_ANY);
      addr4.sin_port = htons(port);
      if (::bind(s4, reinterpret_cast<const sockaddr*>(&addr4),
                 static_cast<SockLen>(sizeof(addr4))) == 0 &&
          ::listen(s4, SOMAXCONN) == 0 && set_nonblocking(s4)) {
        return finish_listener(s4, false);
      }
      close_native(s4);
    }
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
    set_reuse_addr(s);
    const auto addr_len = static_cast<SockLen>(ai->ai_addrlen);
    if (::bind(s, ai->ai_addr, addr_len) != 0 || ::listen(s, SOMAXCONN) != 0 ||
        !set_nonblocking(s)) {
      close_native(s);
      continue;
    }
    return finish_listener(s, false);
  }

  return mf3::core::fail(mf3::core::Errc::Closed);
}

mf3::core::Result<std::optional<std::unique_ptr<TcpStream>>> TcpListener::accept() {
  if (!is_open()) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }

  constexpr int kMaxTransientSkips = 16;
  for (int attempt = 0; attempt < kMaxTransientSkips; ++attempt) {
    const NativeSocket client = ::accept(impl_->sock, nullptr, nullptr);
    if (client == kInvalidSocket) {
      const int err = last_socket_error();
      if (is_would_block(err)) {
        return std::optional<std::unique_ptr<TcpStream>>(std::nullopt);
      }
      if (is_listener_fatal_accept_error(err)) {
        close();
        return mf3::core::fail(mf3::core::Errc::Closed);
      }
      if (is_resource_exhausted_error(err)) {
        // Temporary fd/buffer exhaustion: listener itself stays open.
        return mf3::core::fail(mf3::core::Errc::TooLarge);
      }
      // Single-connection transient error (e.g. EINTR, ECONNABORTED, ECONNRESET):
      // listener stays open; try the next queued connection.
      continue;
    }
    if (!set_tcp_nodelay(client) || !set_nonblocking(client)) {
      // Per-client socket option failure (e.g. peer reset immediately after accept):
      // drop only this client socket and keep listening.
      close_native(client);
      continue;
    }
    auto stream_impl = std::make_unique<TcpStream::Impl>();
    stream_impl->sock = client;
    return std::optional<std::unique_ptr<TcpStream>>(
        std::unique_ptr<TcpStream>(new TcpStream(std::move(stream_impl))));
  }

  return std::optional<std::unique_ptr<TcpStream>>(std::nullopt);
}

std::uint16_t TcpListener::local_port() const noexcept {
  return impl_ != nullptr ? impl_->port : 0;
}

bool TcpListener::is_dual_stack() const noexcept { return is_open() && impl_->dual_stack; }

bool TcpListener::is_open() const noexcept {
  return impl_ != nullptr && impl_->sock != kInvalidSocket;
}

void TcpListener::close() noexcept {
  if (impl_ != nullptr && impl_->sock != kInvalidSocket) {
    close_native(impl_->sock);
    impl_->sock = kInvalidSocket;
    impl_->dual_stack = false;
  }
}

}  // namespace mf3::net
