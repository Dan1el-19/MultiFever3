#pragma once

#include <cstdint>
#include <map>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

struct SequencerConfig {
  // Commands are scheduled this many ticks after the next unsent tick.
  std::uint32_t input_delay_ticks = 2;
  // Per-tick caps so that one TICK_BUNDLE always fits the 1 MiB frame limit.
  std::uint32_t max_commands_per_tick = static_cast<std::uint32_t>(kMaxBundleCommands);
  std::uint32_t max_cmd_bytes_per_tick = 1U << 19;
};

// Host-side command sequencer. It owns the order of the shared world: accepts
// CMD_SUBMIT, schedules each accepted command on a tick and emits one
// TICK_BUNDLE per tick, with the commands sorted deterministically by
// (acting_company_id, client_id, client_seq).
class Sequencer {
 public:
  Sequencer(WorldNonce nonce, Tick first_tick, SequencerConfig cfg = {});

  // Validates and queues a command. Never throws; rejection is in the ack.
  // Check order: resync in progress, nonce, command kind, queue limits.
  [[nodiscard]] CmdAck submit(ClientId from, const CmdSubmit& cmd);

  // Bundle for next_tick() (granted_tick == target_tick); advances next_tick().
  [[nodiscard]] TickBundle emit_next();

  [[nodiscard]] Tick next_tick() const noexcept { return next_tick_; }
  [[nodiscard]] WorldNonce nonce() const noexcept { return nonce_; }

  // While true every submit is rejected with ResyncInProgress.
  void set_resync_in_progress(bool v) noexcept { resync_ = v; }
  [[nodiscard]] bool resync_in_progress() const noexcept { return resync_; }

  // New world session (after a resync): drops all pending commands.
  void reset(WorldNonce nonce, Tick first_tick);

 private:
  struct Pending {
    std::vector<BundleCmd> cmds;
    std::uint64_t data_bytes = 0;
  };

  WorldNonce nonce_;
  Tick next_tick_;
  SequencerConfig cfg_;
  bool resync_ = false;
  std::map<Tick, Pending> pending_;
};

}  // namespace mf3::core
