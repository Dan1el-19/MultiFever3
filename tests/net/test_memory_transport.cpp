#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>

#include "mf3/net/memory_transport.hpp"

using namespace mf3::core;
using namespace mf3::net;

TEST_CASE("in-memory stream delivers bytes with latency and preserves FIFO order",
          "[net][memory_transport]") {
  InMemoryNetwork net;
  auto [a, b] = net.create_link(LinkConfig{.one_way_latency_ms = 25});

  const Bytes first = {1, 2, 3};
  const Bytes second = {4, 5, 6, 7};
  const auto s1 = a->send(first);
  REQUIRE(s1.has_value());
  REQUIRE(*s1 == first.size());

  // Lowering link latency mid-flight must not reorder already-queued bytes.
  net.advance_by(5);
  net.set_link_config(*a, LinkConfig{.one_way_latency_ms = 5});
  const auto s2 = a->send(second);
  REQUIRE(s2.has_value());
  REQUIRE(*s2 == second.size());
  REQUIRE(a->bytes_sent() == first.size() + second.size());

  std::array<std::uint8_t, 16> buf{};
  net.advance_to(24);
  const auto r0 = b->receive(buf);
  REQUIRE(r0.has_value());
  REQUIRE(*r0 == 0);

  net.advance_to(25);
  const auto n = b->receive(buf);
  REQUIRE(n.has_value());
  REQUIRE(*n == first.size() + second.size());
  const Bytes got(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*n));
  REQUIRE(got == Bytes{1, 2, 3, 4, 5, 6, 7});
  REQUIRE(b->bytes_received() == got.size());
}

TEST_CASE("in-memory stream supports fragmentation, graceful close and abrupt drop",
          "[net][memory_transport]") {
  InMemoryNetwork net;
  auto [a, b] = net.create_link(
      LinkConfig{.one_way_latency_ms = 10, .max_send_bytes = 3, .max_receive_bytes = 2});

  const Bytes data = {10, 20, 30, 40, 50};
  const auto n1 = a->send(data);
  REQUIRE(n1.has_value());
  REQUIRE(*n1 == 3);
  const auto n2 = a->send(std::span<const std::uint8_t>(data).subspan(3));
  REQUIRE(n2.has_value());
  REQUIRE(*n2 == 2);
  a->close();

  net.advance_by(10);
  Bytes collected;
  std::array<std::uint8_t, 8> buf{};
  for (;;) {
    const auto r = b->receive(buf);
    if (!r) {
      REQUIRE(r.error() == Errc::Closed);
      break;
    }
    REQUIRE(*r <= 2);
    collected.insert(collected.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*r));
  }
  REQUIRE(collected == data);

  // Abrupt drop discards in-flight bytes immediately.
  auto [c, d] = net.create_link(LinkConfig{.one_way_latency_ms = 50});
  REQUIRE(c->send(data).has_value());
  REQUIRE(net.in_flight_chunks() == 1);
  net.drop_link(*c);
  REQUIRE(net.in_flight_chunks() == 0);
  REQUIRE(d->receive(buf).error() == Errc::Closed);
}
