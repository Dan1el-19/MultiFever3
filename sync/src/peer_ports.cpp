#include "mf3/sync/peer_ports.hpp"

#include <algorithm>
#include <utility>

#include "mf3/core/sync/state_sum.hpp"

namespace mf3::sync {

using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Result;

// ---- HostPort --------------------------------------------------------------

HostPort::HostPort(mf3::net::LockstepHost& host, mf3::core::CompanyId company,
                   std::uint32_t tick_rate_hz, std::uint32_t sum_interval_ticks,
                   bool resync_enabled)
    : host_(host),
      company_(company),
      tick_rate_hz_(tick_rate_hz),
      sum_interval_(sum_interval_ticks),
      timer_(tick_rate_hz),
      resync_enabled_(resync_enabled),
      observed_nonce_(host.nonce()) {}

std::optional<HaltReason> HostPort::halted() const {
  if (resync_enabled_) {
    return host_.halted() ? std::optional(HaltReason::Desync) : std::nullopt;
  }
  return host_.desync_detected() ? std::optional(HaltReason::Desync) : std::nullopt;
}

bool HostPort::resyncing() const {
  if (!resync_enabled_) {
    return false;
  }
  return host_.resync_in_progress() || (host_.desync_detected() && !host_.halted()) ||
         host_.nonce() != observed_nonce_;
}

void HostPort::on_resync_completed() {
  observed_nonce_ = host_.nonce();
  timer_ = TickTimer(tick_rate_hz_);
}

Result<std::uint64_t> HostPort::submit_command(mf3::core::CompanyId company,
                                               mf3::net::OpaqueCommand command) {
  const auto tick = host_.submit_local_command(company, std::move(command));
  if (!tick) {
    return fail(tick.error());
  }
  return std::uint64_t{0};
}

Result<std::uint64_t> HostPort::submit_pause(bool paused) {
  const auto tick = host_.set_pause(paused);
  if (!tick) {
    return fail(tick.error());
  }
  return std::uint64_t{0};
}

Result<std::uint64_t> HostPort::submit_speed(std::uint8_t speed) {
  const auto tick = host_.set_speed(speed);
  if (!tick) {
    return fail(tick.error());
  }
  return std::uint64_t{0};
}

bool HostPort::can_step(TimeMs now) { return host_.can_advance_tick() && timer_.due(now); }

Result<mf3::core::TickBundle> HostPort::begin_step(TimeMs now) {
  auto bundle = host_.advance_tick();
  if (bundle) {
    timer_.on_tick(now);
  }
  return bundle;
}

bool HostPort::sums_due(mf3::core::Tick tick) const {
  return mf3::core::is_sum_tick(tick, sum_interval_);
}

Result<void> HostPort::report_sums(mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums) {
  return host_.record_local_state_sum(tick, std::move(sums));
}

// ---- ClientPort ------------------------------------------------------------

std::optional<HaltReason> ClientPort::halted() const {
  switch (client_.state()) {
    case mf3::net::ClientState::Desynced:
      return resync_enabled_ ? std::nullopt : std::optional(HaltReason::Desync);
    case mf3::net::ClientState::Rejected:
    case mf3::net::ClientState::Disconnected:
      return HaltReason::Disconnected;
    default:
      return std::nullopt;
  }
}

bool ClientPort::resyncing() const {
  if (!resync_enabled_) {
    return false;
  }
  if (client_.state() == mf3::net::ClientState::Desynced || client_.resync_in_progress()) {
    return true;
  }
  return client_.state() == mf3::net::ClientState::Running && observed_nonce_ != 0 &&
         client_.nonce() != observed_nonce_;
}

Result<std::uint64_t> ClientPort::submit_command(mf3::core::CompanyId company,
                                                 mf3::net::OpaqueCommand command) {
  return client_.submit_command(company, std::move(command));
}

Result<std::uint64_t> ClientPort::submit_pause(bool paused) {
  return client_.request_pause(paused);
}

Result<std::uint64_t> ClientPort::submit_speed(std::uint8_t speed) {
  return client_.request_speed(speed);
}

bool ClientPort::can_step(TimeMs) { return client_.can_execute_next_tick(); }

Result<mf3::core::TickBundle> ClientPort::begin_step(TimeMs) { return client_.consume_next_tick(); }

bool ClientPort::sums_due(mf3::core::Tick tick) const {
  return mf3::core::is_sum_tick(tick, client_.state_sum_interval_ticks());
}

Result<void> ClientPort::report_sums(mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums) {
  return client_.submit_state_sum(tick, std::move(sums));
}

// ---- ReplayPort ------------------------------------------------------------

Result<mf3::core::TickBundle> ReplayPort::begin_step(TimeMs) {
  if (mismatch_ || next_ >= log_.records().size()) {
    return fail(Errc::OutOfOrder);
  }
  return log_.records()[next_++].bundle;
}

const TickRecord* ReplayPort::record_of(mf3::core::Tick tick) const {
  for (const TickRecord& rec : log_.records()) {
    if (rec.bundle.target_tick == tick) {
      return &rec;
    }
  }
  return nullptr;
}

bool ReplayPort::sums_due(mf3::core::Tick tick) const {
  const TickRecord* rec = record_of(tick);
  return rec != nullptr && !rec->sums.empty();
}

Result<void> ReplayPort::report_sums(mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums) {
  const TickRecord* rec = record_of(tick);
  if (rec == nullptr) {
    return fail(Errc::NotFound);
  }
  ++sums_checked_;
  auto expected = rec->sums;
  const auto by_id = [](const auto& a, const auto& b) { return a.sum_id < b.sum_id; };
  std::ranges::sort(expected, by_id);
  std::ranges::sort(sums, by_id);
  // First lane (lowest id) that differs; a lane present on one side only differs.
  std::size_t i = 0;
  std::size_t j = 0;
  while (i < expected.size() || j < sums.size()) {
    const bool have_e = i < expected.size();
    const bool have_a = j < sums.size();
    if (have_e && have_a && expected[i] == sums[j]) {
      ++i;
      ++j;
      continue;
    }
    std::uint16_t lane = 0;
    if (have_e && have_a) {
      lane = std::min(expected[i].sum_id, sums[j].sum_id);
    } else {
      lane = have_e ? expected[i].sum_id : sums[j].sum_id;
    }
    mismatch_ = DesyncNote{.tick = tick, .sum_id = lane};
    break;
  }
  return {};
}

}  // namespace mf3::sync
