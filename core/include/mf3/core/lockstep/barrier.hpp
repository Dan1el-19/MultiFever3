#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

// Client-side tick barrier. The game may simulate tick t only after a bundle
// covering t has arrived (target_tick <= t <= granted_tick). When
// may_simulate() is false the caller pauses the simulation through the
// official game API and resumes after the next on_bundle().
class TickBarrier {
 public:
  // `first_tick` is the first tick to simulate in this world session.
  // `max_lead_ticks` bounds how far bundles may run ahead of the simulation.
  TickBarrier(WorldNonce nonce, Tick first_tick, std::uint32_t max_lead_ticks = 1024);

  // Bundles must arrive contiguously: target_tick == one past the previous
  // granted_tick. Errors: WrongNonce, OutOfOrder, BadValue (granted < target),
  // TooLarge (more than max_lead_ticks buffered).
  [[nodiscard]] Result<void> on_bundle(TickBundle bundle);

  [[nodiscard]] bool may_simulate() const noexcept { return next_tick_ < granted_end_; }

  // Commands to apply at the start of next_tick(); empty if none or if the
  // barrier is closed.
  [[nodiscard]] std::span<const BundleCmd> commands_for_next() const noexcept;
  [[nodiscard]] bool paused_for_next() const noexcept;
  [[nodiscard]] std::uint8_t sim_speed_for_next() const noexcept;

  // Marks next_tick() as simulated and returns the TICK_DONE to send.
  // OutOfOrder if the barrier is closed.
  [[nodiscard]] Result<TickDone> complete_tick();

  void reset(WorldNonce nonce, Tick first_tick);

  [[nodiscard]] Tick next_tick() const noexcept { return next_tick_; }
  [[nodiscard]] WorldNonce nonce() const noexcept { return nonce_; }

 private:
  WorldNonce nonce_;
  Tick next_tick_;
  Tick granted_end_;  // one past the highest granted tick
  std::uint32_t max_lead_;
  std::deque<TickBundle> bundles_;
};

// Host-side pacing: the host must not emit a bundle more than max_lead_ticks
// ahead of the slowest client, so a lagging client throttles the session
// instead of buffering without bound. Replaces PID pacing in v1.
class HostPacer {
 public:
  HostPacer(WorldNonce nonce, std::uint32_t max_lead_ticks) noexcept
      : nonce_(nonce), max_lead_(max_lead_ticks) {}

  // `first_tick` is the first tick the client will simulate.
  void add_client(ClientId id, Tick first_tick);
  void remove_client(ClientId id);

  // TICK_DONE must complete exactly the client's next tick.
  // Errors: WrongNonce, UnknownClient, OutOfOrder.
  [[nodiscard]] Result<void> on_tick_done(ClientId id, const TickDone& done);

  // True if emitting the bundle for `target` keeps every client within the lead.
  // Always true with no clients.
  [[nodiscard]] bool can_emit(Tick target) const noexcept;

  // Lowest next tick over all clients; nullopt with no clients.
  [[nodiscard]] std::optional<Tick> slowest_next_tick() const noexcept;
  [[nodiscard]] std::optional<Tick> next_tick_of(ClientId id) const noexcept;
  void reset(WorldNonce nonce);

 private:
  WorldNonce nonce_;
  std::uint32_t max_lead_;
  std::map<ClientId, Tick> next_tick_;  // per client: next tick it will complete
};

}  // namespace mf3::core
