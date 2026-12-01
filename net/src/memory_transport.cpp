#include "mf3/net/memory_transport.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <tuple>
#include <utility>

namespace mf3::net {

struct InMemoryEndpoint::State {
  struct LinkSide {
    std::uint32_t remote_endpoint = 0;
    PeerId remote_peer = kInvalidPeer;
    LinkConfig cfg;
    PeerStats stats;
    std::uint32_t unreliable_sent = 0;
  };

  struct EndpointSlot {
    bool alive = true;
    PeerId next_peer_id = 1;
    std::map<PeerId, LinkSide> links;
    std::deque<TransportEvent> inbox;
  };

  struct ChannelKey {
    std::uint32_t dst_endpoint = 0;
    PeerId dst_peer = kInvalidPeer;
    Channel channel = Channel::Control;

    friend bool operator<(const ChannelKey& a, const ChannelKey& b) noexcept {
      return std::tie(a.dst_endpoint, a.dst_peer, a.channel) <
             std::tie(b.dst_endpoint, b.dst_peer, b.channel);
    }
  };

  struct InFlight {
    TimeMs deliver_at = 0;
    std::uint64_t seq = 0;
    std::uint32_t src_endpoint = 0;
    PeerId src_peer = kInvalidPeer;
    std::uint32_t dst_endpoint = 0;
    PeerId dst_peer = kInvalidPeer;
    std::size_t payload_bytes = 0;
    bool is_disconnect = false;
    TransportEvent event;
  };

  TimeMs now_ms = 0;
  std::uint32_t next_endpoint_id = 1;
  std::uint64_t next_seq = 1;
  std::map<std::uint32_t, EndpointSlot> endpoints;
  std::map<ChannelKey, TimeMs> last_reliable_deliver_at;
  std::map<std::pair<std::uint32_t, PeerId>, TimeMs> last_any_deliver_at;
  std::vector<InFlight> in_flight;

  void flush_due() {
    std::ranges::stable_sort(in_flight, [](const InFlight& a, const InFlight& b) {
      return std::tie(a.deliver_at, a.seq) < std::tie(b.deliver_at, b.seq);
    });

    std::vector<InFlight> remaining;
    remaining.reserve(in_flight.size());

    for (auto& item : in_flight) {
      if (item.deliver_at > now_ms) {
        remaining.push_back(std::move(item));
        continue;
      }

      if (const auto src_it = endpoints.find(item.src_endpoint); src_it != endpoints.end()) {
        if (const auto link_it = src_it->second.links.find(item.src_peer);
            link_it != src_it->second.links.end()) {
          if (link_it->second.stats.queued_bytes >= item.payload_bytes) {
            link_it->second.stats.queued_bytes -= item.payload_bytes;
          } else {
            link_it->second.stats.queued_bytes = 0;
          }
        }
      }

      const auto dst_it = endpoints.find(item.dst_endpoint);
      if (dst_it == endpoints.end() || !dst_it->second.alive) {
        continue;
      }

      if (item.is_disconnect) {
        const auto link_it = dst_it->second.links.find(item.dst_peer);
        if (link_it != dst_it->second.links.end()) {
          dst_it->second.links.erase(link_it);
          dst_it->second.inbox.push_back(std::move(item.event));
        }
        continue;
      }

      const auto link_it = dst_it->second.links.find(item.dst_peer);
      if (link_it == dst_it->second.links.end()) {
        continue;  // link already closed on receiver side
      }
      link_it->second.stats.bytes_received += item.payload_bytes;
      dst_it->second.inbox.push_back(std::move(item.event));
    }

    in_flight = std::move(remaining);
  }
};

// ---- InMemoryEndpoint ------------------------------------------------------

InMemoryEndpoint::InMemoryEndpoint(std::shared_ptr<State> state, std::uint32_t id) noexcept
    : state_(std::move(state)), id_(id) {}

InMemoryEndpoint::~InMemoryEndpoint() {
  if (!state_) {
    return;
  }
  const auto it = state_->endpoints.find(id_);
  if (it == state_->endpoints.end()) {
    return;
  }

  try {
    std::vector<PeerId> active_peers;
    active_peers.reserve(it->second.links.size());
    for (const auto& entry : it->second.links) {
      active_peers.push_back(entry.first);
    }
    for (const PeerId peer_id : active_peers) {
      disconnect(peer_id, 0);
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch)
  }
  it->second.alive = false;
  it->second.inbox.clear();
}

Result<void> InMemoryEndpoint::send(PeerId peer, Channel channel, DeliveryMode mode,
                                    std::span<const std::uint8_t> payload) {
  const auto ep_it = state_->endpoints.find(id_);
  if (ep_it == state_->endpoints.end() || !ep_it->second.alive) {
    return fail(Errc::Closed);
  }
  const auto link_it = ep_it->second.links.find(peer);
  if (link_it == ep_it->second.links.end()) {
    return fail(Errc::Closed);
  }

  auto& link = link_it->second;
  if (payload.size() > link.cfg.max_message_bytes) {
    return fail(Errc::TooLarge);
  }

  link.stats.bytes_sent += payload.size();
  link.stats.rtt_ms =
      static_cast<std::uint32_t>(std::min<TimeMs>(link.cfg.one_way_latency_ms * 2, 0xFFFFFFFFULL));

  if (mode == DeliveryMode::Unreliable && link.cfg.drop_unreliable_every != 0) {
    ++link.unreliable_sent;
    if (link.unreliable_sent % link.cfg.drop_unreliable_every == 0) {
      return {};
    }
  }

  TimeMs deliver_at = state_->now_ms + link.cfg.one_way_latency_ms;
  if (mode == DeliveryMode::ReliableOrdered) {
    const State::ChannelKey key{
        .dst_endpoint = link.remote_endpoint,
        .dst_peer = link.remote_peer,
        .channel = channel,
    };
    auto& last = state_->last_reliable_deliver_at[key];
    deliver_at = std::max(deliver_at, last);
    last = deliver_at;
  }
  auto& last_any = state_->last_any_deliver_at[{link.remote_endpoint, link.remote_peer}];
  last_any = std::max(last_any, deliver_at);

  link.stats.queued_bytes += payload.size();

  MessageReceived msg;
  msg.peer = link.remote_peer;
  msg.channel = channel;
  msg.payload.assign(payload.begin(), payload.end());

  state_->in_flight.push_back(State::InFlight{
      .deliver_at = deliver_at,
      .seq = state_->next_seq++,
      .src_endpoint = id_,
      .src_peer = peer,
      .dst_endpoint = link.remote_endpoint,
      .dst_peer = link.remote_peer,
      .payload_bytes = payload.size(),
      .is_disconnect = false,
      .event = std::move(msg),
  });

  state_->flush_due();
  return {};
}

void InMemoryEndpoint::disconnect(PeerId peer, std::uint16_t reason_code) {
  if (!state_) {
    return;
  }
  const auto ep_it = state_->endpoints.find(id_);
  if (ep_it == state_->endpoints.end()) {
    return;
  }
  const auto link_it = ep_it->second.links.find(peer);
  if (link_it == ep_it->second.links.end()) {
    return;
  }

  const std::uint32_t remote_ep = link_it->second.remote_endpoint;
  const PeerId remote_peer = link_it->second.remote_peer;
  const TimeMs latency = link_it->second.cfg.one_way_latency_ms;
  ep_it->second.links.erase(link_it);

  TimeMs deliver_at = state_->now_ms + latency;
  if (const auto last_it = state_->last_any_deliver_at.find({remote_ep, remote_peer});
      last_it != state_->last_any_deliver_at.end()) {
    deliver_at = std::max(deliver_at, last_it->second);
  }

  state_->in_flight.push_back(State::InFlight{
      .deliver_at = deliver_at,
      .seq = state_->next_seq++,
      .src_endpoint = id_,
      .src_peer = peer,
      .dst_endpoint = remote_ep,
      .dst_peer = remote_peer,
      .payload_bytes = 0,
      .is_disconnect = true,
      .event = PeerDisconnected{.peer = remote_peer, .reason_code = reason_code},
  });
  state_->flush_due();
}

void InMemoryEndpoint::poll(std::vector<TransportEvent>& out) {
  state_->flush_due();
  const auto ep_it = state_->endpoints.find(id_);
  if (ep_it == state_->endpoints.end()) {
    return;
  }
  auto& inbox = ep_it->second.inbox;
  while (!inbox.empty()) {
    out.push_back(std::move(inbox.front()));
    inbox.pop_front();
  }
}

std::optional<PeerStats> InMemoryEndpoint::peer_stats(PeerId peer) const noexcept {
  const auto ep_it = state_->endpoints.find(id_);
  if (ep_it == state_->endpoints.end()) {
    return std::nullopt;
  }
  const auto link_it = ep_it->second.links.find(peer);
  if (link_it == ep_it->second.links.end()) {
    return std::nullopt;
  }
  return link_it->second.stats;
}

bool InMemoryEndpoint::is_connected(PeerId peer) const noexcept {
  const auto ep_it = state_->endpoints.find(id_);
  if (ep_it == state_->endpoints.end()) {
    return false;
  }
  return ep_it->second.links.contains(peer);
}

// ---- InMemoryNetwork -------------------------------------------------------

InMemoryNetwork::InMemoryNetwork() : state_(std::make_shared<InMemoryEndpoint::State>()) {}

InMemoryNetwork::~InMemoryNetwork() = default;

std::unique_ptr<InMemoryEndpoint> InMemoryNetwork::create_endpoint() {
  const std::uint32_t id = state_->next_endpoint_id++;
  state_->endpoints[id] = InMemoryEndpoint::State::EndpointSlot{};
  return std::unique_ptr<InMemoryEndpoint>(new InMemoryEndpoint(state_, id));
}

std::pair<PeerId, PeerId> InMemoryNetwork::connect(InMemoryEndpoint& a, InMemoryEndpoint& b,
                                                   LinkConfig cfg) {
  auto& slot_a = state_->endpoints.at(a.endpoint_id());
  auto& slot_b = state_->endpoints.at(b.endpoint_id());

  const PeerId peer_on_a = slot_a.next_peer_id++;
  const PeerId peer_on_b = slot_b.next_peer_id++;

  const auto rtt =
      static_cast<std::uint32_t>(std::min<TimeMs>(cfg.one_way_latency_ms * 2, 0xFFFFFFFFULL));

  InMemoryEndpoint::State::LinkSide side_a;
  side_a.remote_endpoint = b.endpoint_id();
  side_a.remote_peer = peer_on_b;
  side_a.cfg = cfg;
  side_a.stats.rtt_ms = rtt;

  InMemoryEndpoint::State::LinkSide side_b;
  side_b.remote_endpoint = a.endpoint_id();
  side_b.remote_peer = peer_on_a;
  side_b.cfg = cfg;
  side_b.stats.rtt_ms = rtt;

  slot_a.links[peer_on_a] = side_a;
  slot_b.links[peer_on_b] = side_b;

  slot_a.inbox.emplace_back(PeerConnected{.peer = peer_on_a});
  slot_b.inbox.emplace_back(PeerConnected{.peer = peer_on_b});
  return {peer_on_a, peer_on_b};
}

void InMemoryNetwork::set_link_config(const InMemoryEndpoint& endpoint, PeerId peer,
                                      LinkConfig cfg) {
  const auto ep_it = state_->endpoints.find(endpoint.endpoint_id());
  if (ep_it == state_->endpoints.end()) {
    return;
  }
  const auto link_it = ep_it->second.links.find(peer);
  if (link_it == ep_it->second.links.end()) {
    return;
  }
  const auto rtt =
      static_cast<std::uint32_t>(std::min<TimeMs>(cfg.one_way_latency_ms * 2, 0xFFFFFFFFULL));
  link_it->second.cfg = cfg;
  link_it->second.stats.rtt_ms = rtt;

  const auto remote_it = state_->endpoints.find(link_it->second.remote_endpoint);
  if (remote_it != state_->endpoints.end()) {
    if (const auto rev_it = remote_it->second.links.find(link_it->second.remote_peer);
        rev_it != remote_it->second.links.end()) {
      rev_it->second.cfg = cfg;
      rev_it->second.stats.rtt_ms = rtt;
    }
  }
}

void InMemoryNetwork::drop_link(const InMemoryEndpoint& endpoint, PeerId peer,
                                std::uint16_t reason_code) {
  const auto ep_it = state_->endpoints.find(endpoint.endpoint_id());
  if (ep_it == state_->endpoints.end()) {
    return;
  }
  const auto link_it = ep_it->second.links.find(peer);
  if (link_it == ep_it->second.links.end()) {
    return;
  }

  const std::uint32_t ep_a = endpoint.endpoint_id();
  const std::uint32_t ep_b = link_it->second.remote_endpoint;
  const PeerId peer_b = link_it->second.remote_peer;

  ep_it->second.links.erase(link_it);
  ep_it->second.inbox.emplace_back(PeerDisconnected{.peer = peer, .reason_code = reason_code});

  if (const auto remote_it = state_->endpoints.find(ep_b); remote_it != state_->endpoints.end()) {
    if (const auto rev_it = remote_it->second.links.find(peer_b);
        rev_it != remote_it->second.links.end()) {
      remote_it->second.links.erase(rev_it);
      remote_it->second.inbox.emplace_back(
          PeerDisconnected{.peer = peer_b, .reason_code = reason_code});
    }
  }

  // Drop packets still in flight between the two severed sides.
  std::erase_if(state_->in_flight, [&](const InMemoryEndpoint::State::InFlight& item) {
    return (item.dst_endpoint == ep_a && item.dst_peer == peer) ||
           (item.dst_endpoint == ep_b && item.dst_peer == peer_b);
  });
}

void InMemoryNetwork::advance_to(TimeMs now_ms) {
  if (now_ms > state_->now_ms) {
    state_->now_ms = now_ms;
  }
  state_->flush_due();
}

void InMemoryNetwork::advance_by(TimeMs delta_ms) { advance_to(state_->now_ms + delta_ms); }

TimeMs InMemoryNetwork::now_ms() const noexcept { return state_->now_ms; }

std::size_t InMemoryNetwork::in_flight_count() const noexcept { return state_->in_flight.size(); }

}  // namespace mf3::net
