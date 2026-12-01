#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>

#include "mf3/net/memory_transport.hpp"

using namespace mf3::net;

TEST_CASE("in-memory transport delivers messages with latency and preserves per-channel FIFO",
          "[net][memory_transport]") {
  InMemoryNetwork net;
  auto ep_a = net.create_endpoint();
  auto ep_b = net.create_endpoint();

  const auto [peer_b_on_a, peer_a_on_b] =
      net.connect(*ep_a, *ep_b, LinkConfig{.one_way_latency_ms = 25});

  std::vector<TransportEvent> ev_a;
  std::vector<TransportEvent> ev_b;
  ep_a->poll(ev_a);
  ep_b->poll(ev_b);
  REQUIRE(ev_a.size() == 1);
  REQUIRE(std::holds_alternative<PeerConnected>(ev_a[0]));
  REQUIRE(ev_b.size() == 1);
  REQUIRE(std::holds_alternative<PeerConnected>(ev_b[0]));

  const Bytes first = {1, 2, 3};
  const Bytes second = {4, 5, 6, 7};
  REQUIRE(
      ep_a->send(peer_b_on_a, Channel::Lockstep, DeliveryMode::ReliableOrdered, first).has_value());

  // Lowering link latency mid-flight must not reorder already-queued reliable messages.
  net.advance_by(5);
  net.set_link_config(*ep_a, peer_b_on_a, LinkConfig{.one_way_latency_ms = 5});
  REQUIRE(ep_a->send(peer_b_on_a, Channel::Lockstep, DeliveryMode::ReliableOrdered, second)
              .has_value());

  const auto stats_before = ep_a->peer_stats(peer_b_on_a);
  REQUIRE(stats_before.has_value());
  REQUIRE(stats_before->bytes_sent == first.size() + second.size());
  REQUIRE(stats_before->queued_bytes == first.size() + second.size());

  ev_b.clear();
  net.advance_to(24);
  ep_b->poll(ev_b);
  REQUIRE(ev_b.empty());

  net.advance_to(25);
  ep_b->poll(ev_b);
  REQUIRE(ev_b.size() == 2);
  const auto* m1 = std::get_if<MessageReceived>(&ev_b[0]);
  const auto* m2 = std::get_if<MessageReceived>(&ev_b[1]);
  REQUIRE(m1 != nullptr);
  REQUIRE(m2 != nullptr);
  REQUIRE(m1->peer == peer_a_on_b);
  REQUIRE(m1->channel == Channel::Lockstep);
  REQUIRE(m1->payload == first);
  REQUIRE(m2->payload == second);

  const auto stats_after = ep_a->peer_stats(peer_b_on_a);
  REQUIRE(stats_after.has_value());
  REQUIRE(stats_after->queued_bytes == 0);
}

TEST_CASE("in-memory transport drops only unreliable packets when configured",
          "[net][memory_transport]") {
  InMemoryNetwork net;
  auto ep_a = net.create_endpoint();
  auto ep_b = net.create_endpoint();

  const PeerId peer_b =
      net.connect(*ep_a, *ep_b, LinkConfig{.one_way_latency_ms = 0, .drop_unreliable_every = 2})
          .first;

  std::vector<TransportEvent> drain;
  ep_b->poll(drain);

  const Bytes payload = {0x42};
  for (int i = 0; i < 4; ++i) {
    REQUIRE(ep_a->send(peer_b, Channel::Control, DeliveryMode::Unreliable, payload).has_value());
    REQUIRE(
        ep_a->send(peer_b, Channel::Lockstep, DeliveryMode::ReliableOrdered, payload).has_value());
  }

  std::vector<TransportEvent> ev;
  ep_b->poll(ev);
  int unreliable_count = 0;
  int reliable_count = 0;
  for (const auto& e : ev) {
    if (const auto* m = std::get_if<MessageReceived>(&e)) {
      if (m->channel == Channel::Control) {
        ++unreliable_count;
      } else if (m->channel == Channel::Lockstep) {
        ++reliable_count;
      }
    }
  }
  REQUIRE(unreliable_count == 2);
  REQUIRE(reliable_count == 4);
}

TEST_CASE("in-memory transport enforces max size and distinguishes graceful disconnect vs drop",
          "[net][memory_transport]") {
  InMemoryNetwork net;
  auto ep_a = net.create_endpoint();
  auto ep_b = net.create_endpoint();

  const auto [peer_b, peer_a] =
      net.connect(*ep_a, *ep_b, LinkConfig{.one_way_latency_ms = 10, .max_message_bytes = 8});

  std::vector<TransportEvent> ev_b;
  ep_b->poll(ev_b);
  ev_b.clear();

  const Bytes oversized(9, 0xAB);
  const auto err = ep_a->send(peer_b, Channel::Control, DeliveryMode::ReliableOrdered, oversized);
  REQUIRE_FALSE(err.has_value());
  REQUIRE(err.error() == Errc::TooLarge);

  // Graceful disconnect delivers preceding message before PeerDisconnected.
  const Bytes goodbye = {1, 2, 3, 4};
  REQUIRE(ep_a->send(peer_b, Channel::Control, DeliveryMode::ReliableOrdered, goodbye).has_value());
  ep_a->disconnect(peer_b, 7);
  REQUIRE_FALSE(ep_a->is_connected(peer_b));

  net.advance_by(10);
  ep_b->poll(ev_b);
  REQUIRE(ev_b.size() == 2);
  REQUIRE(std::holds_alternative<MessageReceived>(ev_b[0]));
  const auto* disc = std::get_if<PeerDisconnected>(&ev_b[1]);
  REQUIRE(disc != nullptr);
  REQUIRE(disc->peer == peer_a);
  REQUIRE(disc->reason_code == 7);

  // Abrupt drop removes in-flight packets and disconnects both sides immediately.
  const auto [peer_b2, peer_a2] = net.connect(*ep_a, *ep_b, LinkConfig{.one_way_latency_ms = 50});
  ev_b.clear();
  ep_b->poll(ev_b);
  ev_b.clear();

  REQUIRE(
      ep_a->send(peer_b2, Channel::Lockstep, DeliveryMode::ReliableOrdered, goodbye).has_value());
  REQUIRE(net.in_flight_count() == 1);
  net.drop_link(*ep_a, peer_b2, 99);
  REQUIRE(net.in_flight_count() == 0);
  REQUIRE_FALSE(ep_a->is_connected(peer_b2));
  REQUIRE_FALSE(ep_b->is_connected(peer_a2));

  ep_b->poll(ev_b);
  REQUIRE(ev_b.size() == 1);
  const auto* dropped = std::get_if<PeerDisconnected>(&ev_b[0]);
  REQUIRE(dropped != nullptr);
  REQUIRE(dropped->reason_code == 99);
}
