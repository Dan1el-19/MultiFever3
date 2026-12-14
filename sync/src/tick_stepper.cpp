#include "mf3/sync/tick_stepper.hpp"

#include <algorithm>
#include <limits>
#include <vector>

namespace mf3::sync {

using mf3::core::Errc;
using mf3::core::fail;

TickStepper::TickStepper(TickStepperConfig cfg) noexcept : cfg_(cfg) {
  cfg_.max_steps_per_batch = std::max<std::uint32_t>(cfg_.max_steps_per_batch, 1);
  cfg_.max_queued = std::max<std::size_t>(cfg_.max_queued, 1);
}

void TickStepper::clear_locked() noexcept {
  queue_.clear();
  last_enqueued_.reset();
  has_granted_ = false;
  granted_tick_ = 0;
}

void TickStepper::engage() noexcept {
  try {
    const std::lock_guard lock(mutex_);
    if (!engaged_) clear_locked();
    engaged_ = true;
    silent_batches_ = 0;
    alive_since_batch_ = true;
  } catch (...) {  // NOLINT(bugprone-empty-catch): a failed lock leaves the state unchanged
  }
}

void TickStepper::disengage() noexcept {
  try {
    const std::lock_guard lock(mutex_);
    engaged_ = false;
    clear_locked();
  } catch (...) {  // NOLINT(bugprone-empty-catch): a failed lock leaves the state unchanged
  }
}

bool TickStepper::engaged() const noexcept {
  try {
    const std::lock_guard lock(mutex_);
    return engaged_;
  } catch (...) {
    return false;
  }
}

void TickStepper::reset() noexcept {
  try {
    const std::lock_guard lock(mutex_);
    clear_locked();
    ++stats_.resets;
  } catch (...) {  // NOLINT(bugprone-empty-catch): a failed lock leaves the state unchanged
  }
}

void TickStepper::note_alive() noexcept {
  try {
    const std::lock_guard lock(mutex_);
    alive_since_batch_ = true;
  } catch (...) {  // NOLINT(bugprone-empty-catch): the orphan guard counts one more batch
  }
}

core::Result<void> TickStepper::enqueue(core::Tick tick, std::uint64_t steps) {
  const std::lock_guard lock(mutex_);
  if (!engaged_) return fail(Errc::BadValue);
  if (steps > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max())) {
    return fail(Errc::BadValue);
  }
  if (last_enqueued_ && tick <= *last_enqueued_) return fail(Errc::OutOfOrder);
  if (queue_.size() >= cfg_.max_queued) return fail(Errc::TooLarge);
  queue_.push_back(Entry{.tick = tick, .remaining = steps, .min_swap = std::nullopt});
  last_enqueued_ = tick;
  ++stats_.enqueued_ticks;
  stats_.enqueued_steps += steps;
  if (steps == 0) ++stats_.idle_ticks;
  return {};
}

std::size_t TickStepper::release(const std::function<bool(core::Tick)>& settled) {
  // `settled` may take other locks (LuaBridge's): it is never called under this one, so a caller
  // that holds its own lock and then asks sim_replay_allowed() cannot deadlock against it.
  std::vector<core::Tick> held;
  {
    const std::lock_guard lock(mutex_);
    for (const Entry& entry : queue_) {
      if (!entry.min_swap) held.push_back(entry.tick);
    }
  }
  std::size_t ready = 0;
  for (const core::Tick tick : held) {
    if (settled && !settled(tick)) break;
    ++ready;
  }
  const std::lock_guard lock(mutex_);
  if (ready < held.size()) ++stats_.gate_waits;
  std::size_t released = 0;
  for (Entry& entry : queue_) {
    if (released == ready) break;
    if (entry.min_swap) continue;
    // A reset or a new epoch in between: only the ticks that were judged are released.
    if (entry.tick != held[released]) break;
    // The commands the pump added so far reach CommandList at the latest at the next swap.
    entry.min_swap = swaps_ + 1;
    ++released;
  }
  return released;
}

bool TickStepper::all_granted() const {
  const std::lock_guard lock(mutex_);
  return queue_.empty();
}

void TickStepper::note_swap() noexcept {
  try {
    const std::lock_guard lock(mutex_);
    ++swaps_;
    ++stats_.swaps;
  } catch (...) {  // NOLINT(bugprone-empty-catch): cannot happen for std::mutex in practice
  }
}

std::uint64_t TickStepper::swaps() const noexcept {
  try {
    const std::lock_guard lock(mutex_);
    return swaps_;
  } catch (...) {
    return 0;
  }
}

StepGrant TickStepper::grant(std::int32_t game_speed) noexcept {
  try {
    const std::lock_guard lock(mutex_);
    if (!engaged_) {
      ++stats_.passthrough_batches;
      return StepGrant{.steps = game_speed, .from_budget = false, .run = true, .tick = 0};
    }
    if (alive_since_batch_) {
      alive_since_batch_ = false;
      silent_batches_ = 0;
    } else if (++silent_batches_ > cfg_.orphan_batches) {
      // The session is gone without telling: the world belongs to the game again.
      engaged_ = false;
      clear_locked();
      ++stats_.orphaned;
      ++stats_.passthrough_batches;
      return StepGrant{.steps = game_speed, .from_budget = false, .run = true, .tick = 0};
    }
    if (queue_.empty() || queue_.front().min_swap.value_or(swaps_ + 1) > swaps_) {
      ++stats_.skipped_batches;
      return StepGrant{.steps = 0, .from_budget = true, .run = false, .tick = 0};
    }
    Entry& front = queue_.front();
    if (front.remaining == 0) {
      // A tick without steps: one pause step, so its dt = 0 script update and its tickCount
      // increment happen once per tick on every peer, after the tick's commands.
      const core::Tick tick = front.tick;
      queue_.pop_front();
      has_granted_ = true;
      granted_tick_ = tick;
      ++stats_.idle_grants;
      return StepGrant{.steps = 0, .from_budget = true, .run = true, .tick = tick};
    }
    const std::uint64_t take = std::min<std::uint64_t>(front.remaining, cfg_.max_steps_per_batch);
    front.remaining -= take;
    const core::Tick tick = front.tick;
    if (front.remaining == 0) queue_.pop_front();
    has_granted_ = true;
    granted_tick_ = tick;
    stats_.granted_steps += take;
    ++stats_.granting_batches;
    return StepGrant{
        .steps = static_cast<std::int32_t>(take), .from_budget = true, .run = true, .tick = tick};
  } catch (...) {
    // Without the lock nothing is known: skip the batch (no update, no pause step).
    return StepGrant{.steps = 0, .from_budget = true, .run = false, .tick = 0};
  }
}

void TickStepper::complete(std::int32_t granted, std::int64_t updates_before,
                           std::int64_t updates_after) noexcept {
  try {
    const std::lock_guard lock(mutex_);
    if (updates_before < 0 || updates_after < updates_before) return;
    const std::int64_t delta = updates_after - updates_before;
    stats_.completed_steps += static_cast<std::uint64_t>(delta);
    if (delta != granted) ++stats_.short_batches;
  } catch (...) {  // NOLINT(bugprone-empty-catch): statistics only
  }
}

bool TickStepper::sim_replay_allowed(core::Tick job_tick) const noexcept {
  try {
    const std::lock_guard lock(mutex_);
    if (!engaged_) return true;
    return has_granted_ && job_tick <= granted_tick_;
  } catch (...) {
    return false;
  }
}

TickStepperStats TickStepper::stats() const {
  const std::lock_guard lock(mutex_);
  TickStepperStats out = stats_;
  out.queued = queue_.size();
  return out;
}

}  // namespace mf3::sync
