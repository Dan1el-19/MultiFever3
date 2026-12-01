#include "mf3/net/memory_transport.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace mf3::net {

struct InMemoryStream::State {
  struct StreamSlot {
    bool alive = true;
    bool open = true;
    bool write_open = true;
    bool peer_closed_arrived = false;
    std::uint32_t peer_id = 0;
    LinkConfig cfg;
    std::uint64_t bytes_sent = 0;
    std::uint64_t bytes_received = 0;
    TimeMs last_deliver_at = 0;
    std::deque<mf3::core::Bytes> inbox;
    std::size_t inbox_offset = 0;
    std::size_t inbox_bytes = 0;
  };

  struct InFlight {
    TimeMs deliver_at = 0;
    std::uint64_t seq = 0;
    std::uint32_t dst_id = 0;
    bool is_eof = false;
    mf3::core::Bytes data;
  };

  TimeMs now_ms = 0;
  std::uint32_t next_id = 1;
  std::uint64_t next_seq = 1;
  std::map<std::uint32_t, StreamSlot> streams;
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
      const auto it = streams.find(item.dst_id);
      if (it == streams.end() || !it->second.alive || !it->second.open) {
        continue;
      }
      if (item.is_eof) {
        it->second.peer_closed_arrived = true;
      } else if (!item.data.empty()) {
        it->second.inbox_bytes += item.data.size();
        it->second.inbox.push_back(std::move(item.data));
      }
    }

    in_flight = std::move(remaining);
  }
};

// ---- InMemoryStream --------------------------------------------------------

InMemoryStream::InMemoryStream(std::shared_ptr<State> state, std::uint32_t id) noexcept
    : state_(std::move(state)), id_(id) {}

InMemoryStream::~InMemoryStream() {
  if (!state_) {
    return;
  }
  close();
  if (const auto it = state_->streams.find(id_); it != state_->streams.end()) {
    it->second.alive = false;
    it->second.inbox.clear();
    it->second.inbox_offset = 0;
    it->second.inbox_bytes = 0;
  }
}

mf3::core::Result<std::size_t> InMemoryStream::send(std::span<const std::uint8_t> data) {
  const auto it = state_->streams.find(id_);
  if (it == state_->streams.end() || !it->second.open || !it->second.write_open) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  const auto peer_it = state_->streams.find(it->second.peer_id);
  if (peer_it == state_->streams.end() || !peer_it->second.alive || !peer_it->second.open) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  if (data.empty()) {
    return std::size_t{0};
  }

  const std::size_t n = std::min(data.size(), it->second.cfg.max_send_bytes);
  if (n == 0) {
    return std::size_t{0};
  }

  const TimeMs deliver_at =
      std::max(state_->now_ms + it->second.cfg.one_way_latency_ms, peer_it->second.last_deliver_at);
  peer_it->second.last_deliver_at = deliver_at;
  it->second.bytes_sent += n;

  mf3::core::Bytes chunk(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(n));
  state_->in_flight.push_back(State::InFlight{
      .deliver_at = deliver_at,
      .seq = state_->next_seq++,
      .dst_id = it->second.peer_id,
      .is_eof = false,
      .data = std::move(chunk),
  });
  state_->flush_due();
  return n;
}

mf3::core::Result<std::size_t> InMemoryStream::receive(std::span<std::uint8_t> buffer) {
  state_->flush_due();
  const auto it = state_->streams.find(id_);
  if (it == state_->streams.end() || !it->second.open) {
    return mf3::core::fail(mf3::core::Errc::Closed);
  }
  auto& slot = it->second;
  if (slot.inbox_bytes == 0) {
    if (slot.peer_closed_arrived) {
      return mf3::core::fail(mf3::core::Errc::Closed);
    }
    return std::size_t{0};
  }

  const std::size_t n = std::min({buffer.size(), slot.inbox_bytes, slot.cfg.max_receive_bytes});
  std::size_t copied = 0;
  while (copied < n && !slot.inbox.empty()) {
    auto& front = slot.inbox.front();
    const std::size_t avail = front.size() - slot.inbox_offset;
    const std::size_t take = std::min(n - copied, avail);
    std::copy_n(front.data() + slot.inbox_offset, take, buffer.data() + copied);
    copied += take;
    slot.inbox_offset += take;
    if (slot.inbox_offset >= front.size()) {
      slot.inbox.pop_front();
      slot.inbox_offset = 0;
    }
  }
  slot.inbox_bytes -= copied;
  slot.bytes_received += copied;
  return copied;
}

void InMemoryStream::shutdown_write() noexcept {
  if (!state_) {
    return;
  }
  const auto it = state_->streams.find(id_);
  if (it == state_->streams.end() || !it->second.open || !it->second.write_open) {
    return;
  }
  it->second.write_open = false;

  const auto peer_it = state_->streams.find(it->second.peer_id);
  if (peer_it == state_->streams.end() || !peer_it->second.alive) {
    return;
  }
  const TimeMs deliver_at =
      std::max(state_->now_ms + it->second.cfg.one_way_latency_ms, peer_it->second.last_deliver_at);
  peer_it->second.last_deliver_at = deliver_at;

  try {
    state_->in_flight.push_back(State::InFlight{
        .deliver_at = deliver_at,
        .seq = state_->next_seq++,
        .dst_id = it->second.peer_id,
        .is_eof = true,
        .data = {},
    });
    state_->flush_due();
  } catch (...) {  // NOLINT(bugprone-empty-catch)
  }
}

bool InMemoryStream::is_open() const noexcept {
  if (!state_) {
    return false;
  }
  const auto it = state_->streams.find(id_);
  return it != state_->streams.end() && it->second.open;
}

void InMemoryStream::close() noexcept {
  if (!state_) {
    return;
  }
  shutdown_write();
  if (const auto it = state_->streams.find(id_); it != state_->streams.end()) {
    it->second.open = false;
    it->second.write_open = false;
  }
}

std::uint64_t InMemoryStream::bytes_sent() const noexcept {
  const auto it = state_->streams.find(id_);
  return it == state_->streams.end() ? 0 : it->second.bytes_sent;
}

std::uint64_t InMemoryStream::bytes_received() const noexcept {
  const auto it = state_->streams.find(id_);
  return it == state_->streams.end() ? 0 : it->second.bytes_received;
}

// ---- InMemoryNetwork -------------------------------------------------------

InMemoryNetwork::InMemoryNetwork() : state_(std::make_shared<InMemoryStream::State>()) {}

InMemoryNetwork::~InMemoryNetwork() = default;

std::pair<std::unique_ptr<InMemoryStream>, std::unique_ptr<InMemoryStream>>
InMemoryNetwork::create_link(LinkConfig cfg) {
  const std::uint32_t id_a = state_->next_id++;
  const std::uint32_t id_b = state_->next_id++;

  InMemoryStream::State::StreamSlot a;
  a.peer_id = id_b;
  a.cfg = cfg;
  a.last_deliver_at = state_->now_ms;

  InMemoryStream::State::StreamSlot b;
  b.peer_id = id_a;
  b.cfg = cfg;
  b.last_deliver_at = state_->now_ms;

  state_->streams[id_a] = std::move(a);
  state_->streams[id_b] = std::move(b);

  return {
      std::unique_ptr<InMemoryStream>(new InMemoryStream(state_, id_a)),
      std::unique_ptr<InMemoryStream>(new InMemoryStream(state_, id_b)),
  };
}

void InMemoryNetwork::set_link_config(const InMemoryStream& stream, LinkConfig cfg) {
  const auto it = state_->streams.find(stream.stream_id());
  if (it == state_->streams.end()) {
    return;
  }
  it->second.cfg = cfg;
  if (const auto peer_it = state_->streams.find(it->second.peer_id);
      peer_it != state_->streams.end()) {
    peer_it->second.cfg = cfg;
  }
}

void InMemoryNetwork::drop_link(const InMemoryStream& stream) {
  const auto it = state_->streams.find(stream.stream_id());
  if (it == state_->streams.end()) {
    return;
  }
  const std::uint32_t id_a = stream.stream_id();
  const std::uint32_t id_b = it->second.peer_id;
  it->second.peer_closed_arrived = true;
  it->second.inbox.clear();
  it->second.inbox_offset = 0;
  it->second.inbox_bytes = 0;
  if (const auto peer_it = state_->streams.find(id_b); peer_it != state_->streams.end()) {
    peer_it->second.peer_closed_arrived = true;
    peer_it->second.inbox.clear();
    peer_it->second.inbox_offset = 0;
    peer_it->second.inbox_bytes = 0;
  }
  std::erase_if(state_->in_flight, [&](const InMemoryStream::State::InFlight& item) {
    return item.dst_id == id_a || item.dst_id == id_b;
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

std::size_t InMemoryNetwork::in_flight_chunks() const noexcept { return state_->in_flight.size(); }

}  // namespace mf3::net
