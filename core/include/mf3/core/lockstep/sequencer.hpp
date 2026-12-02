#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

struct SequencerConfig {
  // Commands are scheduled this many ticks after the next unsent tick.
  std::uint32_t input_delay_ticks = 2;
  // Per-tick caps so that one TICK_BUNDLE always fits the 1 MiB frame limit.
  std::uint32_t max_commands_per_tick = static_cast<std::uint32_t>(kMaxBundleCommands);
  std::uint32_t max_cmd_bytes_per_tick = static_cast<std::uint32_t>(kMaxBundleCmdBytes);
  // Host-side policy cap per command (cannot exceed protocol constant kMaxCmdData).
  // Commands above this policy are rejected with CmdRejectReason::PayloadTooLarge.
  std::size_t max_cmd_bytes = kMaxCmdData;
  bool initial_paused = false;
  std::uint8_t initial_sim_speed = 1;
};

// Host-side command sequencer. It owns the order of the shared world: accepts
// CMD_SUBMIT, schedules each accepted command on a tick and emits one
// TICK_BUNDLE per tick, with the commands sorted deterministically by
// (acting_company_id, client_id, client_seq). Also owns deterministic pause
// and simulation speed transitions stamped onto each emitted TickBundle.
class Sequencer {
 public:
  Sequencer(WorldNonce nonce, Tick first_tick, SequencerConfig cfg = {});

  // Validates and queues a command. Never throws; rejection is in the ack.
  // Check order: resync in progress, nonce, command kind, queue limits.
  [[nodiscard]] CmdAck submit(ClientId from, const CmdSubmit& cmd);

  // Schedules a pause or speed transition. Pausing takes effect on next_tick();
  // unpausing and speed changes take effect after input_delay_ticks.
  [[nodiscard]] Result<Tick> schedule_pause(bool paused);
  [[nodiscard]] Result<Tick> schedule_speed(std::uint8_t speed);

  // Bundle for next_tick() (granted_tick == target_tick); advances next_tick().
  [[nodiscard]] TickBundle emit_next();

  [[nodiscard]] Tick next_tick() const noexcept { return next_tick_; }
  [[nodiscard]] WorldNonce nonce() const noexcept { return nonce_; }
  [[nodiscard]] bool paused() const noexcept { return paused_; }
  [[nodiscard]] std::uint8_t sim_speed() const noexcept { return sim_speed_; }
  [[nodiscard]] const SequencerConfig& config() const noexcept { return cfg_; }

  // While true every submit is rejected with ResyncInProgress.
  void set_resync_in_progress(bool v) noexcept { resync_ = v; }
  [[nodiscard]] bool resync_in_progress() const noexcept { return resync_; }

  // Accepted commands not yet emitted in any TICK_BUNDLE: exactly the ones reset() would
  // drop. A host can use it to warn or refuse when a resync would lose queued commands.
  [[nodiscard]] std::size_t pending_command_count() const noexcept;

  // New world session (after a resync): drops all pending commands and sim changes.
  void reset(WorldNonce nonce, Tick first_tick);

 private:
  struct Pending {
    std::vector<BundleCmd> cmds;
    std::uint64_t data_bytes = 0;
  };

  struct PendingSimChange {
    std::optional<bool> paused;
    std::optional<std::uint8_t> sim_speed;
  };

  WorldNonce nonce_;
  Tick next_tick_;
  SequencerConfig cfg_;
  bool paused_ = false;
  std::uint8_t sim_speed_ = 1;
  bool resync_ = false;
  std::map<Tick, Pending> pending_;
  std::map<Tick, PendingSimChange> pending_sim_;
};

}  // namespace mf3::core
