#pragma once

// Stepping of the game world per lockstep tick (D-161, PROGRESS.md section 6 hook 2).
//
// The session decides how many simulation updates a tick gets (`steps_for_tick`); this class
// carries that budget from the thread that runs the session (the UI thread of the bridge's pump)
// to the game's "Simulation Thread", which asks for it once per batch at the unique call of
// CGameTime::GetSpeed inside GameSim::Step (docs/re_notes/loop_state_ptr_40444.md §1.3, §1.4).
// Portable and thread-safe; the game side (hooks) only calls the three thread-specific entry
// points below.
//
// Ordering contract [STAT for the game's batch order (tick_step_40444.md), HYPOTHESIS for the
// bridge threads: every CommandList::Add of the bridge runs on the thread that runs
// CommandList::Swap, the list has no lock]:
//   1. The pump runs tick T: the tick's local commands are released into CommandList::Add, the
//      remote ones are queued for replay, then `enqueue(T, steps)`.
//   2. `release(settled)` gives the tick a `min_swap` = swaps() + 1 once `settled(T)` is true
//      (the replays that go through CommandList::Add, such as builds, have been added).
//   3. CGame::Sync on the Main Thread moves the pending commands into the batch with
//      CommandList::Swap, the hook calls `note_swap()` after the swap has completed, and Sync then
//      wakes the Simulation Thread (docs/re_notes/tick_step_40444.md section 2).
//   4. The batch applies the swapped commands, then GameSim::Step asks `grant()`: the front tick
//      is granted only in a batch whose swap number is >= its min_swap, so the tick's commands
//      are always applied before its first update and never after.
//   5. The pump starts tick T+1 only when every queued step has been granted (`all_granted()`):
//      the batch that runs T's steps has started, so T+1's commands reach the next swap at the
//      earliest and are applied after T's last update.
// A batch never takes steps of two ticks. A batch without an eligible tick takes 0 steps, which
// is the game's own pause path (safe, loop_state_ptr_40444.md §7).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

#include "mf3/core/types.hpp"

namespace mf3::sync {

struct TickStepperConfig {
  // Most updates one GameSim::Step may run. A tick with more steps takes several batches.
  std::uint32_t max_steps_per_batch = 16;
  // Most ticks queued at once (the driver queues one; a larger queue is a bug).
  std::size_t max_queued = 64;
  // Batches in a row without any sign of life from the pump after which the stepper lets the
  // game run on its own speed again (a session that ended without disengaging must not freeze a
  // single player world). At 2.5 to 5 batches per second, 150 batches are 30 to 60 s.
  std::uint32_t orphan_batches = 150;
};

struct StepGrant {
  std::int32_t steps = 0;    // the value GetSpeed returns to GameSim::Step
  bool from_budget = false;  // false: the game's own speed passed through (not engaged)
  core::Tick tick = 0;       // the tick the steps belong to (from_budget && steps > 0)
};

struct TickStepperStats {
  std::uint64_t enqueued_ticks = 0;
  std::uint64_t enqueued_steps = 0;
  std::uint64_t granted_steps = 0;
  std::uint64_t completed_steps = 0;      // updates the game reported after budget batches
  std::uint64_t granting_batches = 0;     // batches that got steps
  std::uint64_t idle_batches = 0;         // engaged batches that got 0 steps
  std::uint64_t passthrough_batches = 0;  // batches while not engaged
  std::uint64_t short_batches = 0;        // batches whose update delta differed from the grant
  std::uint64_t swaps = 0;
  std::uint64_t resets = 0;
  std::uint64_t orphaned = 0;    // disengaged by the orphan guard
  std::uint64_t gate_waits = 0;  // release() calls that stopped at an unsettled tick
  std::size_t queued = 0;
};

class TickStepper {
 public:
  explicit TickStepper(TickStepperConfig cfg = {}) noexcept;

  // ---- Pump thread -------------------------------------------------------------------------

  // From now on the world runs only the updates of the budget (none until a tick is queued).
  void engage() noexcept;
  // Back to the game's own speed; the queue is dropped.
  void disengage() noexcept;
  // Lock-free: read by the game's hooks on every thread.
  [[nodiscard]] bool engaged() const noexcept { return engaged_.load(std::memory_order_acquire); }
  // Drops the queued ticks (freeze, resync, world change); stays engaged.
  void reset() noexcept;
  // Sign of life of the pump (see TickStepperConfig::orphan_batches).
  void note_alive() noexcept;

  // Queues `steps` updates for `tick`, held until release(). steps == 0 queues nothing.
  // Errors: BadValue (not engaged, or steps above INT32_MAX), TooLarge (queue full),
  // OutOfOrder (tick not newer than the last queued one).
  [[nodiscard]] core::Result<void> enqueue(core::Tick tick, std::uint64_t steps);

  // Releases held ticks in order while `settled(tick)` is true (no `settled`: always).
  // Returns the number of ticks released by this call. `settled` is called without the
  // stepper's lock held, so it may take locks of its own.
  std::size_t release(const std::function<bool(core::Tick)>& settled = {});

  // Nothing held and nothing left to grant: the pump may start the next tick.
  [[nodiscard]] bool all_granted() const;

  // ---- Main Thread (after CommandList::Swap returns, inside CGame::Sync) ---------------------

  void note_swap() noexcept;
  [[nodiscard]] std::uint64_t swaps() const noexcept;

  // ---- Simulation Thread (GetSpeed inside GameSim::Step) -----------------------------------

  // The step count of this batch. Not engaged: `game_speed` unchanged.
  [[nodiscard]] StepGrant grant(std::int32_t game_speed) noexcept;
  // After GameSim::Step: the update counter before and after the batch (when both were read).
  void complete(std::int32_t granted, std::int64_t updates_before,
                std::int64_t updates_after) noexcept;

  // ---- Any thread ----------------------------------------------------------------------------

  // May the Lua replay in the simulation state run a remote command of `job_tick` now? Always
  // while not engaged; while engaged only up to the newest tick whose steps were granted, so a
  // command of tick T never runs inside an update of tick T-1.
  [[nodiscard]] bool sim_replay_allowed(core::Tick job_tick) const noexcept;

  [[nodiscard]] TickStepperStats stats() const;

 private:
  struct Entry {
    core::Tick tick = 0;
    std::uint64_t remaining = 0;
    std::optional<std::uint64_t> min_swap;  // set by release()
  };

  void clear_locked() noexcept;

  TickStepperConfig cfg_;
  mutable std::mutex mutex_;
  std::deque<Entry> queue_;
  std::optional<core::Tick> last_enqueued_;
  std::atomic<bool> engaged_{false};  // written under mutex_, read without it (engaged())
  std::uint32_t silent_batches_ = 0;
  bool alive_since_batch_ = false;
  bool has_granted_ = false;
  core::Tick granted_tick_ = 0;
  std::uint64_t swaps_ = 0;
  TickStepperStats stats_{};
};

}  // namespace mf3::sync
