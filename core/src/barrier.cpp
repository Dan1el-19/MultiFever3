#include "mf3/core/lockstep/barrier.hpp"

#include <algorithm>
#include <utility>

namespace mf3::core {

TickBarrier::TickBarrier(WorldNonce nonce, Tick first_tick, std::uint32_t max_lead_ticks)
    : nonce_(nonce), next_tick_(first_tick), granted_end_(first_tick), max_lead_(max_lead_ticks) {}

Result<void> TickBarrier::on_bundle(TickBundle bundle) {
  if (bundle.world_session_nonce != nonce_) {
    return fail(Errc::WrongNonce);
  }
  if (bundle.target_tick != granted_end_) {
    return fail(Errc::OutOfOrder);
  }
  if (bundle.granted_tick < bundle.target_tick) {
    return fail(Errc::BadValue);
  }
  // Compare in a form that cannot overflow for hostile granted_tick values.
  if (bundle.granted_tick - next_tick_ >= max_lead_) {
    return fail(Errc::TooLarge);
  }
  granted_end_ = bundle.granted_tick + 1;
  bundles_.push_back(std::move(bundle));
  return {};
}

std::span<const BundleCmd> TickBarrier::commands_for_next() const noexcept {
  if (!may_simulate() || bundles_.empty()) {
    return {};
  }
  const TickBundle& front = bundles_.front();
  if (front.target_tick != next_tick_) {
    return {};  // idle tick inside (target_tick, granted_tick]
  }
  return front.cmds;
}

bool TickBarrier::paused_for_next() const noexcept {
  if (!may_simulate() || bundles_.empty()) {
    return false;
  }
  return bundles_.front().paused;
}

std::uint8_t TickBarrier::sim_speed_for_next() const noexcept {
  if (!may_simulate() || bundles_.empty()) {
    return 1;
  }
  return bundles_.front().sim_speed;
}

Result<TickDone> TickBarrier::complete_tick() {
  if (!may_simulate()) {
    return fail(Errc::OutOfOrder);
  }
  TickDone done;
  done.world_session_nonce = nonce_;
  done.completed_tick = next_tick_;
  ++next_tick_;
  if (!bundles_.empty() && next_tick_ > bundles_.front().granted_tick) {
    bundles_.pop_front();
  }
  return done;
}

void TickBarrier::reset(WorldNonce nonce, Tick first_tick) {
  nonce_ = nonce;
  next_tick_ = first_tick;
  granted_end_ = first_tick;
  bundles_.clear();
}

void HostPacer::add_client(ClientId id, Tick first_tick) { next_tick_[id] = first_tick; }

void HostPacer::remove_client(ClientId id) { next_tick_.erase(id); }

Result<void> HostPacer::on_tick_done(ClientId id, const TickDone& done) {
  if (done.world_session_nonce != nonce_) {
    return fail(Errc::WrongNonce);
  }
  const auto it = next_tick_.find(id);
  if (it == next_tick_.end()) {
    return fail(Errc::UnknownClient);
  }
  if (done.completed_tick != it->second) {
    return fail(Errc::OutOfOrder);
  }
  ++it->second;
  return {};
}

bool HostPacer::can_emit(Tick target) const noexcept {
  return std::ranges::all_of(next_tick_, [&](const auto& kv) {
    // target < next + max_lead, written without overflow.
    return target < kv.second || target - kv.second < max_lead_;
  });
}

std::optional<Tick> HostPacer::slowest_next_tick() const noexcept {
  if (next_tick_.empty()) {
    return std::nullopt;
  }
  const auto it = std::ranges::min_element(
      next_tick_, [](const auto& a, const auto& b) { return a.second < b.second; });
  return it->second;
}

std::optional<Tick> HostPacer::next_tick_of(ClientId id) const noexcept {
  const auto it = next_tick_.find(id);
  if (it == next_tick_.end()) {
    return std::nullopt;
  }
  return it->second;
}

void HostPacer::reset(WorldNonce nonce) {
  nonce_ = nonce;
  next_tick_.clear();
}

}  // namespace mf3::core
