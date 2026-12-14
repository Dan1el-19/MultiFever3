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
// Ordering contract [STAT: docs/re_notes/tick_step_40444.md, build 40444; HYPOTHESIS for the
// bridge threads]:
//   1. The pump runs tick T: the tick's local commands are released into CommandList::Add, the
//      remote ones are queued for replay, then `enqueue(T, steps)` (also for steps == 0).
//   2. `release(settled)` gives the tick a `min_swap` = swaps() + 1 once `settled(T)` is true
//      (the replays that go through CommandList::Add, such as builds, have been added).
//   3. CGame::Sync on the Main Thread moves the pending commands into the batch with
//      CommandList::Swap; `note_swap()` runs after Swap returned (post-call hook).
//   4. The batch applies the swapped commands, then asks `grant()` before GameSim::Step: the
//      front tick is granted only in a batch whose swap number is >= its min_swap, so the tick's
//      commands are always applied before its first update and never after.
//   5. The pump starts tick T+1 only when every queued tick has been granted (`all_granted()`):
//      the batch that runs T has started, so T+1's commands reach the next swap at the earliest.
// A batch never takes two ticks. A tick with steps runs them (split over batches above
// `max_steps_per_batch`); a tick without steps (a paused session) runs exactly one GameSim::Step
// with 0 updates, the game's pause path. A batch without an eligible tick does not run
// GameSim::Step at all (`run == false`): the pause path is not neutral, it advances
// GameTime.tickCount, which seeds vehicle order, account rotation and street epochs, and it runs
// every game script with dt = 0 (tick_step_40444.md §5), so its count must be the same on every
// peer, which only a count per tick guarantees.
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
  // 4 is the native maximum at 4x and one tick per batch (tick_step_40444.md §6.3): a batch never
  // costs more than a native 4x batch, which keeps CalcGuiFrameTime and the game's speed estimate
  // where the game itself would put them.
  std::uint32_t max_steps_per_batch = 4;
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
  bool run = true;           // false: skip GameSim::Step in this batch (engaged, no tick)
  core::Tick tick = 0;       // the tick the batch belongs to (from_budget && run)
};

struct TickStepperStats {
  std::uint64_t enqueued_ticks = 0;
  std::uint64_t enqueued_steps = 0;
  std::uint64_t granted_steps = 0;
  std::uint64_t completed_steps = 0;      // updates the game reported after budget batches
  std::uint64_t granting_batches = 0;     // batches that got steps
  std::uint64_t idle_ticks = 0;           // ticks without steps (queued)
  std::uint64_t idle_grants = 0;          // batches that ran one pause step for such a tick
  std::uint64_t skipped_batches = 0;      // engaged batches without a tick: no GameSim::Step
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
  [[nodiscard]] bool engaged() const noexcept;
  // Drops the queued ticks (freeze, resync, world change); stays engaged.
  void reset() noexcept;
  // Sign of life of the pump (see TickStepperConfig::orphan_batches).
  void note_alive() noexcept;

  // Queues `steps` updates for `tick`, held until release(). steps == 0 queues one pause step.
  // Errors: BadValue (not engaged, or steps above INT32_MAX), TooLarge (queue full),
  // OutOfOrder (tick not newer than the last queued one).
  [[nodiscard]] core::Result<void> enqueue(core::Tick tick, std::uint64_t steps);

  // Releases held ticks in order while `settled(tick)` is true (no `settled`: always).
  // Returns the number of ticks released by this call. `settled` is called without the
  // stepper's lock held, so it may take locks of its own.
  std::size_t release(const std::function<bool(core::Tick)>& settled = {});

  // Nothing held and nothing left to grant: the pump may start the next tick.
  [[nodiscard]] bool all_granted() const;

  // ---- Main Thread (after CommandList::Swap, inside CGame::Sync) -----------------------------

  void note_swap() noexcept;
  [[nodiscard]] std::uint64_t swaps() const noexcept;

  // ---- Simulation Thread (before GameSim::Step) ---------------------------------------------

  // The step count of this batch. Not engaged: `game_speed` unchanged and `run`. Engaged: the
  // front tick's steps (or one pause step for a tick without steps) once eligible, else `run`
  // false.
  [[nodiscard]] StepGrant grant(std::int32_t game_speed) noexcept;
  // After GameSim::Step: the update counter before and after the batch (when both were read).
  void complete(std::int32_t granted, std::int64_t updates_before,
                std::int64_t updates_after) noexcept;

  // ---- Any thread ----------------------------------------------------------------------------

  // May the Lua replay in the simulation state run a remote command of `job_tick` now? Always
  // while not engaged; while engaged only up to the newest tick that was granted (steps or its
  // pause step), so a command of tick T never runs inside an update of tick T-1.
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
  bool engaged_ = false;
  std::uint32_t silent_batches_ = 0;
  bool alive_since_batch_ = false;
  bool has_granted_ = false;
  core::Tick granted_tick_ = 0;
  std::uint64_t swaps_ = 0;
  TickStepperStats stats_{};
};

}  // namespace mf3::sync
