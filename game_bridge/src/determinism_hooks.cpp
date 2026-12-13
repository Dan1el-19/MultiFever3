#include "mf3/bridge/determinism_hooks.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <optional>
#include <safetyhook.hpp>
#include <utility>

#include "mf3/bridge/os_hooks.hpp"

namespace mf3::bridge {
namespace {

template <class... Args>
void logf(LogFn log, const char* format, Args... args) noexcept {
  if (log == nullptr) return;
  std::array<char, 320> line{};
  static_cast<void>(std::snprintf(line.data(), line.size(), format, args...));
  log(line.data());
}

core::Result<void> fail_step(const char** failed_step_out, core::Errc err,
                             const char* step) noexcept {
  if (failed_step_out != nullptr) *failed_step_out = step;
  return core::fail(err);
}

// ===========================================================================
// Hook 1: GameScriptSystem Pool (Option A: two post-call MidHooks)
// ===========================================================================

struct ScriptPoolState {
  std::mutex mutex;
  std::atomic<bool> active{false};
  std::atomic<std::uint64_t> branch_overrides{0};
  std::atomic<std::uint64_t> count_overrides{0};
  safetyhook::MidHook hook1;
  safetyhook::MidHook hook2;
};

ScriptPoolState g_script_pool;

void on_script_pool_hwc_1(safetyhook::Context& ctx) noexcept {
  if (!g_script_pool.active.load(std::memory_order_acquire)) return;
  ctx.rax = 1;
  g_script_pool.branch_overrides.fetch_add(1, std::memory_order_relaxed);
}

void on_script_pool_hwc_2(safetyhook::Context& ctx) noexcept {
  if (!g_script_pool.active.load(std::memory_order_acquire)) return;
  ctx.rax = 1;
  g_script_pool.count_overrides.fetch_add(1, std::memory_order_relaxed);
}

// ===========================================================================
// Hook 2: GameSim::Step + GetSpeed + StartGameSim / StopGameSim / RunGameSimLoop
// ===========================================================================

using GetUpdateCountFn = std::int32_t (*)(const void* cgt);
using GetGameTimeFn = std::int64_t (*)(const void* cgt);

struct SimStepState {
  std::mutex mutex;
  std::atomic<bool> active{false};
  LogFn log = nullptr;

  GetUpdateCountFn get_update_count = nullptr;
  GetGameTimeFn get_game_time = nullptr;

  std::atomic<WorldStoppedCallback> on_world_stopped{nullptr};
  std::atomic<SimStepOverrideFn> step_override{nullptr};

  std::atomic<bool> world_active{false};
  std::atomic<std::uint64_t> world_generation{0};
  std::atomic<std::uint64_t> last_stopped_generation{0};
  std::atomic<std::uint64_t> world_stop_count{0};
  std::atomic<std::uint32_t> sim_thread_id{0};
  std::atomic<std::int64_t> published_updates{-1};
  std::atomic<std::int64_t> published_game_time{-1};

  std::atomic<std::uint64_t> start_calls{0};
  std::atomic<std::uint64_t> stop_calls{0};
  std::atomic<std::uint64_t> loop_entries{0};
  std::atomic<std::uint64_t> loop_exits{0};
  std::atomic<std::uint64_t> step_calls{0};
  std::atomic<std::uint64_t> get_speed_sim_calls{0};
  std::atomic<std::uint64_t> get_speed_other_calls{0};
  std::atomic<std::uint64_t> read_failures{0};

  safetyhook::InlineHook start_sim_hook;
  safetyhook::InlineHook stop_sim_hook;
  safetyhook::InlineHook sim_loop_hook;
  safetyhook::InlineHook sim_step_hook;
  safetyhook::InlineHook get_speed_hook;
};

SimStepState g_sim;

thread_local bool t_in_sim_step = false;
thread_local bool t_awaiting_get_speed = false;
thread_local const void* t_active_cgt = nullptr;

// ===========================================================================
// Hook 2b (D-161): per-tick stepping on top of hook 2
// ===========================================================================
//
// The session's ticks queue their update budget in a TickStepper. Before each GameSim::Step the
// stepper decides the batch: the front tick's steps, one pause step for a tick without steps, or
// no GameSim::Step at all; the GetSpeed override of hook 2 returns the decided steps. A post-call
// hook on CommandList::Swap (inside CGame::Sync on the Main Thread, before the Simulation Thread
// is signalled) counts the swaps, so a tick is granted only in a batch whose swapped commands
// include everything the pump added for it. GetTickCount answers from updateCount, and
// CalcGuiFrameTime takes its fixed 200 ms while the stepper is engaged.
// [STAT] docs/re_notes/tick_step_40444.md (build 40444).

struct TickStepState {
  std::mutex mutex;
  std::atomic<bool> active{false};
  std::atomic<mf3::sync::TickStepper*> stepper{nullptr};
  std::atomic<std::uint64_t> swaps{0};
  std::atomic<std::uint64_t> overrides{0};
  std::atomic<std::uint64_t> skipped_batches{0};
  std::atomic<std::uint64_t> first_batches{0};
  std::atomic<std::uint64_t> tick_count_reads{0};
  std::atomic<std::uint64_t> gui_frame_pins{0};
  std::atomic<std::uint64_t> adds_off_thread{0};
  std::atomic<bool> add_thread_logged{false};
  std::atomic<std::uint32_t> swap_thread_id{0};
  // World generation of the last batch the stepper saw (its first batch runs the pause path).
  std::atomic<std::uint64_t> last_batch_generation{0};
  // tickCount anchors of the running world: T0 (the game's tickCount) and U0 (its updateCount)
  // at the first GameSim::Step of `anchor_generation`. Written by the Simulation Thread, read on
  // any thread: anchor_generation is cleared first and set last (a sequence check).
  std::atomic<std::uint64_t> anchor_generation{0};
  std::atomic<std::int64_t> anchor_ticks{0};
  std::atomic<std::int64_t> anchor_updates{0};
  safetyhook::InlineHook swap_hook;
  safetyhook::InlineHook tick_count_hook;
  safetyhook::MidHook gui_frame_hook;
};

TickStepState g_tick;

// The decision for the batch the Simulation Thread is in (set before GameSim::Step).
struct TickBatch {
  bool decided = false;  // false: the game's own speed (stepper not engaged)
  std::int32_t steps = 0;
};
thread_local TickBatch t_tick_batch;
// Set by the GetSpeed override, read after GameSim::Step returns (same Simulation Thread).
thread_local std::int32_t t_tick_granted = -1;
thread_local std::int64_t t_tick_before = -1;

mf3::sync::TickStepper* engaged_tick_stepper() noexcept {
  if (!g_tick.active.load(std::memory_order_acquire)) return nullptr;
  auto* stepper = g_tick.stepper.load(std::memory_order_acquire);
  if (stepper == nullptr || !stepper->engaged()) return nullptr;
  return stepper;
}

// CommandList::Swap(this, ...): the four register arguments are passed through unchanged
// [HYPOTHESIS on the arity; the caller CGame::Sync uses only the return register, if any].
std::uintptr_t cmd_swap_detour(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c,
                               std::uintptr_t d) noexcept {
  const auto result = g_tick.swap_hook.unsafe_call<std::uintptr_t>(a, b, c, d);
  if (g_tick.active.load(std::memory_order_acquire)) {
    g_tick.swap_thread_id.store(static_cast<std::uint32_t>(GetCurrentThreadId()),
                                std::memory_order_release);
    g_tick.swaps.fetch_add(1, std::memory_order_relaxed);
    if (auto* stepper = g_tick.stepper.load(std::memory_order_acquire); stepper != nullptr) {
      stepper->note_swap();
    }
  }
  return result;
}

// Entry of CalcGuiFrameTime(bucket, sampleUs, forceFixed): forceFixed (R8B) = 1 returns the fixed
// 200 ms frame time [STAT], so batches of several steps do not stretch the GUI frame time.
void on_calc_gui_frame_time(safetyhook::Context& ctx) noexcept {
  if (engaged_tick_stepper() == nullptr) return;
  ctx.r8 = (ctx.r8 & ~static_cast<std::uintptr_t>(0xFF)) | 1U;
  g_tick.gui_frame_pins.fetch_add(1, std::memory_order_relaxed);
}

std::int32_t original_tick_count(const void* cgt) noexcept {
  return g_tick.tick_count_hook.unsafe_call<std::int32_t>(cgt);
}

// CGameTime::GetTickCount: T0 + (updateCount - U0) for the running world, so tickCount follows
// the world's updates instead of the game's batches, which differ between peers (the pause path
// adds one per batch). Return type int32 [HYPOTHESIS: the readers use 32-bit arithmetic].
std::int32_t tick_count_detour(const void* cgt) noexcept {
  if (!g_tick.active.load(std::memory_order_acquire) || cgt == nullptr ||
      g_sim.get_update_count == nullptr || !g_sim.world_active.load(std::memory_order_acquire)) {
    return original_tick_count(cgt);
  }
  const std::uint64_t gen = g_sim.world_generation.load(std::memory_order_acquire);
  const std::uint64_t g1 = g_tick.anchor_generation.load(std::memory_order_acquire);
  const std::int64_t t0 = g_tick.anchor_ticks.load(std::memory_order_acquire);
  const std::int64_t u0 = g_tick.anchor_updates.load(std::memory_order_acquire);
  const std::uint64_t g2 = g_tick.anchor_generation.load(std::memory_order_acquire);
  if (g1 == 0 || g1 != g2 || g1 != gen) return original_tick_count(cgt);
  std::int32_t updates = -1;
  try {
    updates = g_sim.get_update_count(cgt);
  } catch (...) {
    return original_tick_count(cgt);
  }
  if (updates < 0) return original_tick_count(cgt);
  g_tick.tick_count_reads.fetch_add(1, std::memory_order_relaxed);
  return synthetic_tick_count(t0, u0, updates);
}

void capture_tick_anchors(const void* cgt) noexcept {
  const std::uint64_t gen = g_sim.world_generation.load(std::memory_order_acquire);
  if (gen == 0 || g_tick.anchor_generation.load(std::memory_order_acquire) == gen) return;
  // get_speed_detour published the counter right before calling the override.
  const std::int64_t updates = g_sim.published_updates.load(std::memory_order_acquire);
  if (updates < 0) return;
  std::int32_t ticks = -1;
  try {
    ticks = original_tick_count(cgt);
  } catch (...) {
    return;
  }
  if (ticks < 0) return;
  g_tick.anchor_generation.store(0, std::memory_order_release);
  g_tick.anchor_ticks.store(ticks, std::memory_order_release);
  g_tick.anchor_updates.store(updates, std::memory_order_release);
  g_tick.anchor_generation.store(gen, std::memory_order_release);
  if (g_sim.log != nullptr) {
    const DWORD last_error = GetLastError();
    logf(g_sim.log, "tick_step: tickCount anchor gen=%llu tickCount=%d updateCount=%lld",
         static_cast<unsigned long long>(gen), ticks, static_cast<long long>(updates));
    SetLastError(last_error);
  }
}

// Before GameSim::Step. Returns false when the batch must not run GameSim::Step.
bool tick_step_before_batch() noexcept {
  t_tick_batch = {};
  t_tick_granted = -1;
  t_tick_before = -1;
  if (!g_tick.active.load(std::memory_order_acquire)) return true;
  auto* stepper = g_tick.stepper.load(std::memory_order_acquire);
  if (stepper == nullptr) return true;
  g_tick.overrides.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t gen = g_sim.world_generation.load(std::memory_order_acquire);
  const bool first = g_tick.last_batch_generation.exchange(gen, std::memory_order_acq_rel) != gen;
  if (first && stepper->engaged()) {
    // The first batch of a world (a resync's reload) runs the pause path on every peer without
    // consuming a tick: it captures the tickCount anchors before anything advances the world.
    g_tick.first_batches.fetch_add(1, std::memory_order_relaxed);
    t_tick_batch = TickBatch{.decided = true, .steps = 0};
    return true;
  }
  const mf3::sync::StepGrant grant = stepper->grant(-1);
  if (!grant.from_budget) return true;
  if (!grant.run) {
    g_tick.skipped_batches.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  t_tick_batch = TickBatch{.decided = true, .steps = grant.steps};
  return true;
}

std::int32_t tick_step_override(std::int32_t game_speed, const void* cgt) noexcept {
  if (!g_tick.active.load(std::memory_order_acquire)) return game_speed;
  capture_tick_anchors(cgt);
  if (!t_tick_batch.decided) return game_speed;
  t_tick_granted = t_tick_batch.steps;
  t_tick_before = g_sim.published_updates.load(std::memory_order_acquire);
  return t_tick_batch.steps;
}

void tick_step_after_batch(std::optional<std::int64_t> after) noexcept {
  const std::int32_t granted = std::exchange(t_tick_granted, -1);
  const std::int64_t before = std::exchange(t_tick_before, -1);
  t_tick_batch = {};
  if (granted < 0) return;
  auto* stepper = g_tick.stepper.load(std::memory_order_acquire);
  if (stepper == nullptr || !after) return;
  stepper->complete(granted, before, *after);
}

void tick_step_world_stopped() noexcept {
  if (!g_tick.active.load(std::memory_order_acquire)) return;
  g_tick.anchor_generation.store(0, std::memory_order_release);
  // The queued budget belonged to the world that is gone; an engaged stepper stays engaged so the
  // next world (a resync's reload) starts without free-running updates.
  if (auto* stepper = g_tick.stepper.load(std::memory_order_acquire); stepper != nullptr) {
    stepper->reset();
  }
}

struct SimStepScope {
  SimStepScope() noexcept {
    t_in_sim_step = true;
    t_awaiting_get_speed = true;
    t_active_cgt = nullptr;
  }
  ~SimStepScope() {
    t_active_cgt = nullptr;
    t_awaiting_get_speed = false;
    t_in_sim_step = false;
  }
  SimStepScope(const SimStepScope&) = delete;
  SimStepScope& operator=(const SimStepScope&) = delete;
};

std::optional<std::int64_t> read_and_publish_cgt(const void* cgt) noexcept {
  if (cgt == nullptr || g_sim.get_update_count == nullptr) return std::nullopt;
  std::int32_t updates = -1;
  std::int64_t game_time = -1;
  try {
    updates = g_sim.get_update_count(cgt);
    if (g_sim.get_game_time != nullptr) {
      game_time = g_sim.get_game_time(cgt);
    }
  } catch (...) {
    g_sim.read_failures.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  if (updates < 0) {
    g_sim.read_failures.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  g_sim.published_updates.store(updates, std::memory_order_release);
  if (game_time >= 0) {
    g_sim.published_game_time.store(game_time, std::memory_order_release);
  }
  return static_cast<std::int64_t>(updates);
}

void mark_world_stopped(void* game, const char* source) noexcept {
  const std::uint64_t gen = g_sim.world_generation.load(std::memory_order_acquire);
  g_sim.world_active.store(false, std::memory_order_release);
  g_sim.sim_thread_id.store(0, std::memory_order_release);
  g_sim.published_updates.store(-1, std::memory_order_release);
  g_sim.published_game_time.store(-1, std::memory_order_release);
  std::uint64_t prev = g_sim.last_stopped_generation.load(std::memory_order_acquire);
  while (prev < gen) {
    if (g_sim.last_stopped_generation.compare_exchange_weak(prev, gen, std::memory_order_acq_rel,
                                                            std::memory_order_acquire)) {
      g_sim.world_stop_count.fetch_add(1, std::memory_order_acq_rel);
      tick_step_world_stopped();
      if (const auto cb = g_sim.on_world_stopped.load(std::memory_order_acquire); cb != nullptr) {
        cb();
      }
      if (g_sim.log != nullptr) {
        const DWORD last_error = GetLastError();
        logf(g_sim.log, "sim_step: world stopped (%s) gen=%llu game=%p", source,
             static_cast<unsigned long long>(gen), game);
        SetLastError(last_error);
      }
      break;
    }
  }
}

void start_sim_detour(void* game) noexcept {
  g_sim.start_calls.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t gen = g_sim.world_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
  g_sim.published_updates.store(-1, std::memory_order_release);
  g_sim.published_game_time.store(-1, std::memory_order_release);
  g_sim.world_active.store(true, std::memory_order_release);
  if (g_sim.log != nullptr) {
    const DWORD last_error = GetLastError();
    logf(g_sim.log, "sim_step: world started gen=%llu game=%p",
         static_cast<unsigned long long>(gen), game);
    SetLastError(last_error);
  }
  g_sim.start_sim_hook.unsafe_call<void>(game);
}

void stop_sim_detour(void* game) noexcept {
  g_sim.stop_calls.fetch_add(1, std::memory_order_relaxed);
  g_sim.stop_sim_hook.unsafe_call<void>(game);
  mark_world_stopped(game, "StopGameSim");
}

void sim_loop_detour(void* game) noexcept {
  g_sim.loop_entries.fetch_add(1, std::memory_order_relaxed);
  g_sim.sim_thread_id.store(static_cast<std::uint32_t>(GetCurrentThreadId()),
                            std::memory_order_release);
  g_sim.sim_loop_hook.unsafe_call<void>(game);
  g_sim.loop_exits.fetch_add(1, std::memory_order_relaxed);
  mark_world_stopped(game, "RunGameSimLoop");
}

void sim_step_detour(void* sim, std::uint64_t frame_time_us) noexcept {
  const SimStepScope scope;
  if (!tick_step_before_batch()) {
    // Engaged and no eligible tick: neither updates nor the pause path in this batch.
    g_sim.step_calls.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  g_sim.sim_step_hook.unsafe_call<void>(sim, frame_time_us);
  std::optional<std::int64_t> after;
  if (t_active_cgt != nullptr) {
    after = read_and_publish_cgt(t_active_cgt);
  }
  tick_step_after_batch(after);
  g_sim.step_calls.fetch_add(1, std::memory_order_relaxed);
}

std::int32_t get_speed_detour(const void* cgt) noexcept {
  if (!t_in_sim_step || !t_awaiting_get_speed) {
    g_sim.get_speed_other_calls.fetch_add(1, std::memory_order_relaxed);
    return g_sim.get_speed_hook.unsafe_call<std::int32_t>(cgt);
  }
  t_awaiting_get_speed = false;
  t_active_cgt = cgt;
  g_sim.get_speed_sim_calls.fetch_add(1, std::memory_order_relaxed);
  static_cast<void>(read_and_publish_cgt(cgt));
  const auto speed = g_sim.get_speed_hook.unsafe_call<std::int32_t>(cgt);
  if (const auto override_fn = g_sim.step_override.load(std::memory_order_acquire);
      override_fn != nullptr) {
    return override_fn(speed, cgt);
  }
  return speed;
}

// ===========================================================================
// Hook 3: Free entity ID range sort in EndModification
// ===========================================================================

struct FreeIdSortState {
  std::mutex mutex;
  std::atomic<bool> active{false};
  std::atomic<std::uint64_t> insert_calls{0};
  std::atomic<std::uint64_t> sorted_batches{0};
  std::atomic<std::uint64_t> sorted_ids{0};
  safetyhook::InlineHook insert_hook;
};

FreeIdSortState g_free_id_sort;

void* free_id_insert_detour(void* deque_this, void* sret_iter, std::size_t where_off,
                            std::int32_t* first, std::int32_t* last) noexcept {
  if (g_free_id_sort.active.load(std::memory_order_acquire)) {
    g_free_id_sort.insert_calls.fetch_add(1, std::memory_order_relaxed);
    const std::size_t count = sort_free_id_range(first, last);
    if (count > 1) {
      g_free_id_sort.sorted_batches.fetch_add(1, std::memory_order_relaxed);
      g_free_id_sort.sorted_ids.fetch_add(count, std::memory_order_relaxed);
    }
  }
  return g_free_id_sort.insert_hook.unsafe_call<void*>(deque_this, sret_iter, where_off, first,
                                                       last);
}

// ===========================================================================
// Hook 4: api.util.getLocalTime post-call MidHook
// ===========================================================================

struct GetLocalTimeState {
  std::mutex mutex;
  std::atomic<bool> active{false};
  bool owns_localtime_utc = false;
  std::atomic<SimThreadPredicate> is_sim_thread{nullptr};
  std::atomic<SimUpdateCountReader> read_update_count{nullptr};
  std::atomic<std::uint64_t> applied{0};
  std::atomic<std::uint64_t> outside{0};
  std::atomic<std::uint64_t> no_counter{0};
  safetyhook::MidHook post_call_hook;
};

GetLocalTimeState g_get_local_time;

void on_get_local_time_post_call(safetyhook::Context& ctx) noexcept {
  if (!g_get_local_time.active.load(std::memory_order_acquire)) return;
  const auto pred = g_get_local_time.is_sim_thread.load(std::memory_order_acquire);
  if (pred == nullptr || !pred()) {
    g_get_local_time.outside.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  const auto reader = g_get_local_time.read_update_count.load(std::memory_order_acquire);
  const auto counter = reader != nullptr ? reader() : std::nullopt;
  if (!counter || *counter < 0) {
    g_get_local_time.no_counter.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  ctx.rax = game_xtime_ticks(static_cast<std::uint64_t>(*counter));
  g_get_local_time.applied.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

// ===========================================================================
// Hook 1 public API
// ===========================================================================

core::Result<ScriptPoolTargets> activate_script_pool_hook(std::span<std::byte> image, LogFn log,
                                                          std::uint32_t expected_update_rva,
                                                          const char** failed_step_out) noexcept {
  const auto stop = [&](core::Errc error, const char* step) -> core::Result<ScriptPoolTargets> {
    const auto reason = core::to_string(error);
    logf(log, "det_script_pool DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()),
         reason.data());
    static_cast<void>(fail_step(failed_step_out, error, step));
    return core::fail(error);
  };
  try {
    const std::lock_guard lock(g_script_pool.mutex);
    if (g_script_pool.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    const char* step = "image";
    const auto targets = resolve_script_pool_targets(image, expected_update_rva, &step);
    if (!targets) return stop(targets.error(), step);

    auto h1 = safetyhook::MidHook::create(image.data() + targets->hwc_post_1_rva,
                                          on_script_pool_hwc_1, safetyhook::MidHook::StartDisabled);
    if (!h1) return stop(core::Errc::BadValue, "hook1 could not be created");
    auto h2 = safetyhook::MidHook::create(image.data() + targets->hwc_post_2_rva,
                                          on_script_pool_hwc_2, safetyhook::MidHook::StartDisabled);
    if (!h2) return stop(core::Errc::BadValue, "hook2 could not be created");

    g_script_pool.branch_overrides.store(0, std::memory_order_relaxed);
    g_script_pool.count_overrides.store(0, std::memory_order_relaxed);
    g_script_pool.hook1 = std::move(*h1);
    g_script_pool.hook2 = std::move(*h2);
    g_script_pool.active.store(true, std::memory_order_release);
    const bool enabled =
        g_script_pool.hook1.enable().has_value() && g_script_pool.hook2.enable().has_value();
    if (!enabled) {
      g_script_pool.active.store(false, std::memory_order_release);
      g_script_pool.hook2 = safetyhook::MidHook{};
      g_script_pool.hook1 = safetyhook::MidHook{};
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    logf(log, "det_script_pool ACTIVE: pool=0x%x hwc1=0x%x hwc2=0x%x tp_ctor=0x%x",
         targets->pool_fn_rva, targets->hwc_post_1_rva, targets->hwc_post_2_rva,
         targets->tp_ctor_rva);
    return *targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_script_pool_hook() noexcept {
  try {
    const std::lock_guard lock(g_script_pool.mutex);
    g_script_pool.active.store(false, std::memory_order_release);
    g_script_pool.hook2 = safetyhook::MidHook{};
    g_script_pool.hook1 = safetyhook::MidHook{};
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool script_pool_hook_active() noexcept {
  return g_script_pool.active.load(std::memory_order_acquire);
}

ScriptPoolStats script_pool_stats() noexcept {
  return {
      .branch_overrides = g_script_pool.branch_overrides.load(std::memory_order_relaxed),
      .count_overrides = g_script_pool.count_overrides.load(std::memory_order_relaxed),
  };
}

// ===========================================================================
// Hook 2 public API
// ===========================================================================

core::Result<SimStepTargets> activate_sim_step_hook(std::span<std::byte> image, LogFn log,
                                                    const char** failed_step_out) noexcept {
  const auto stop = [&](core::Errc error, const char* step) -> core::Result<SimStepTargets> {
    const auto reason = core::to_string(error);
    logf(log, "det_sim_step DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()),
         reason.data());
    static_cast<void>(fail_step(failed_step_out, error, step));
    return core::fail(error);
  };
  try {
    const std::lock_guard lock(g_sim.mutex);
    if (g_sim.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    const char* step = "image";
    const auto targets = resolve_sim_step_targets(image, &step);
    if (!targets) return stop(targets.error(), step);

    auto h_start = safetyhook::InlineHook::create(image.data() + targets->start_sim_rva,
                                                  reinterpret_cast<void*>(&start_sim_detour),
                                                  safetyhook::InlineHook::StartDisabled);
    if (!h_start) return stop(core::Errc::BadValue, "StartGameSim hook could not be created");
    auto h_stop = safetyhook::InlineHook::create(image.data() + targets->stop_sim_rva,
                                                 reinterpret_cast<void*>(&stop_sim_detour),
                                                 safetyhook::InlineHook::StartDisabled);
    if (!h_stop) return stop(core::Errc::BadValue, "StopGameSim hook could not be created");
    auto h_loop = safetyhook::InlineHook::create(image.data() + targets->sim_loop_rva,
                                                 reinterpret_cast<void*>(&sim_loop_detour),
                                                 safetyhook::InlineHook::StartDisabled);
    if (!h_loop) return stop(core::Errc::BadValue, "RunGameSimLoop hook could not be created");
    auto h_step = safetyhook::InlineHook::create(image.data() + targets->sim_step_rva,
                                                 reinterpret_cast<void*>(&sim_step_detour),
                                                 safetyhook::InlineHook::StartDisabled);
    if (!h_step) return stop(core::Errc::BadValue, "GameSim::Step hook could not be created");
    auto h_speed = safetyhook::InlineHook::create(image.data() + targets->get_speed_rva,
                                                  reinterpret_cast<void*>(&get_speed_detour),
                                                  safetyhook::InlineHook::StartDisabled);
    if (!h_speed)
      return stop(core::Errc::BadValue, "CGameTime::GetSpeed hook could not be created");

    g_sim.log = log;
    g_sim.get_update_count =
        reinterpret_cast<GetUpdateCountFn>(image.data() + targets->get_update_count_rva);
    g_sim.get_game_time =
        reinterpret_cast<GetGameTimeFn>(image.data() + targets->get_game_time_rva);
    g_sim.world_active.store(false, std::memory_order_relaxed);
    g_sim.world_generation.store(0, std::memory_order_relaxed);
    g_sim.last_stopped_generation.store(0, std::memory_order_relaxed);
    g_sim.world_stop_count.store(0, std::memory_order_relaxed);
    g_sim.sim_thread_id.store(0, std::memory_order_relaxed);
    g_sim.published_updates.store(-1, std::memory_order_relaxed);
    g_sim.published_game_time.store(-1, std::memory_order_relaxed);
    g_sim.start_calls.store(0, std::memory_order_relaxed);
    g_sim.stop_calls.store(0, std::memory_order_relaxed);
    g_sim.loop_entries.store(0, std::memory_order_relaxed);
    g_sim.loop_exits.store(0, std::memory_order_relaxed);
    g_sim.step_calls.store(0, std::memory_order_relaxed);
    g_sim.get_speed_sim_calls.store(0, std::memory_order_relaxed);
    g_sim.get_speed_other_calls.store(0, std::memory_order_relaxed);
    g_sim.read_failures.store(0, std::memory_order_relaxed);

    g_sim.start_sim_hook = std::move(*h_start);
    g_sim.stop_sim_hook = std::move(*h_stop);
    g_sim.sim_loop_hook = std::move(*h_loop);
    g_sim.sim_step_hook = std::move(*h_step);
    g_sim.get_speed_hook = std::move(*h_speed);
    g_sim.active.store(true, std::memory_order_release);

    const bool enabled =
        g_sim.start_sim_hook.enable().has_value() && g_sim.stop_sim_hook.enable().has_value() &&
        g_sim.sim_loop_hook.enable().has_value() && g_sim.sim_step_hook.enable().has_value() &&
        g_sim.get_speed_hook.enable().has_value();
    if (!enabled) {
      g_sim.active.store(false, std::memory_order_release);
      g_sim.get_speed_hook = safetyhook::InlineHook{};
      g_sim.sim_step_hook = safetyhook::InlineHook{};
      g_sim.sim_loop_hook = safetyhook::InlineHook{};
      g_sim.stop_sim_hook = safetyhook::InlineHook{};
      g_sim.start_sim_hook = safetyhook::InlineHook{};
      g_sim.get_update_count = nullptr;
      g_sim.get_game_time = nullptr;
      g_sim.log = nullptr;
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }

    logf(log,
         "det_sim_step ACTIVE: start=0x%x stop=0x%x loop=0x%x step=0x%x get_speed=0x%x "
         "get_update_count=0x%x get_game_time=0x%x",
         targets->start_sim_rva, targets->stop_sim_rva, targets->sim_loop_rva,
         targets->sim_step_rva, targets->get_speed_rva, targets->get_update_count_rva,
         targets->get_game_time_rva);
    return *targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_sim_step_hook() noexcept {
  try {
    const std::lock_guard lock(g_sim.mutex);
    g_sim.active.store(false, std::memory_order_release);
    g_sim.get_speed_hook = safetyhook::InlineHook{};
    g_sim.sim_step_hook = safetyhook::InlineHook{};
    g_sim.sim_loop_hook = safetyhook::InlineHook{};
    g_sim.stop_sim_hook = safetyhook::InlineHook{};
    g_sim.start_sim_hook = safetyhook::InlineHook{};
    g_sim.get_update_count = nullptr;
    g_sim.get_game_time = nullptr;
    g_sim.world_active.store(false, std::memory_order_release);
    g_sim.sim_thread_id.store(0, std::memory_order_release);
    g_sim.published_updates.store(-1, std::memory_order_release);
    g_sim.published_game_time.store(-1, std::memory_order_release);
    g_sim.on_world_stopped.store(nullptr, std::memory_order_release);
    g_sim.step_override.store(nullptr, std::memory_order_release);
    g_sim.log = nullptr;
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool sim_step_hook_active() noexcept { return g_sim.active.load(std::memory_order_acquire); }

bool sim_step_is_simulation_thread() noexcept {
  if (!g_sim.active.load(std::memory_order_acquire)) return false;
  if (t_in_sim_step) return true;
  const std::uint32_t sim_tid = g_sim.sim_thread_id.load(std::memory_order_acquire);
  return sim_tid != 0 && static_cast<std::uint32_t>(GetCurrentThreadId()) == sim_tid;
}

std::uint32_t sim_step_thread_id() noexcept {
  return g_sim.sim_thread_id.load(std::memory_order_acquire);
}

std::optional<std::int64_t> sim_step_live_update_count() noexcept {
  if (!g_sim.active.load(std::memory_order_acquire)) return std::nullopt;
  if (t_in_sim_step && t_active_cgt != nullptr) {
    return read_and_publish_cgt(t_active_cgt);
  }
  return sim_step_published_update_count();
}

std::optional<std::int64_t> sim_step_published_update_count() noexcept {
  if (!g_sim.active.load(std::memory_order_acquire)) return std::nullopt;
  const std::int64_t updates = g_sim.published_updates.load(std::memory_order_acquire);
  if (updates < 0) return std::nullopt;
  return updates;
}

SimStepWorldState sim_step_world_state() noexcept {
  SimStepWorldState out;
  if (!g_sim.active.load(std::memory_order_acquire)) return out;
  out.available = true;
  out.world_active = g_sim.world_active.load(std::memory_order_acquire);
  out.world_generation = g_sim.world_generation.load(std::memory_order_acquire);
  out.world_stop_count = g_sim.world_stop_count.load(std::memory_order_acquire);
  out.step_calls = g_sim.step_calls.load(std::memory_order_acquire);
  const std::int64_t updates = g_sim.published_updates.load(std::memory_order_acquire);
  if (updates >= 0) out.update_count = updates;
  const std::int64_t game_time = g_sim.published_game_time.load(std::memory_order_acquire);
  if (game_time >= 0) out.game_time = game_time;
  return out;
}

SimStepStats sim_step_stats() noexcept {
  return {
      .start_calls = g_sim.start_calls.load(std::memory_order_relaxed),
      .stop_calls = g_sim.stop_calls.load(std::memory_order_relaxed),
      .loop_entries = g_sim.loop_entries.load(std::memory_order_relaxed),
      .loop_exits = g_sim.loop_exits.load(std::memory_order_relaxed),
      .step_calls = g_sim.step_calls.load(std::memory_order_relaxed),
      .get_speed_sim_calls = g_sim.get_speed_sim_calls.load(std::memory_order_relaxed),
      .get_speed_other_calls = g_sim.get_speed_other_calls.load(std::memory_order_relaxed),
      .read_failures = g_sim.read_failures.load(std::memory_order_relaxed),
  };
}

void set_sim_step_world_stopped_callback(WorldStoppedCallback cb) noexcept {
  g_sim.on_world_stopped.store(cb, std::memory_order_release);
}

void set_sim_step_override(SimStepOverrideFn fn) noexcept {
  g_sim.step_override.store(fn, std::memory_order_release);
}

// ===========================================================================
// Hook 2b public API (D-161)
// ===========================================================================

core::Result<void> activate_tick_step_hook(std::span<std::byte> image, LogFn log,
                                           const TickStepTargets& targets,
                                           std::uint32_t max_steps_per_batch,
                                           const char** failed_step_out) noexcept {
  const auto stop = [&](core::Errc error, const char* step) -> core::Result<void> {
    const auto reason = core::to_string(error);
    logf(log, "det_tick_step DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()),
         reason.data());
    static_cast<void>(fail_step(failed_step_out, error, step));
    return core::fail(error);
  };
  const auto in_image = [&](std::uint32_t rva) { return rva != 0 && rva < image.size(); };
  try {
    const std::lock_guard lock(g_tick.mutex);
    if (g_tick.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    if (!g_sim.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::NotFound, "det_sim_step is not active");
    }
    if (!in_image(targets.cmd_swap_rva)) return stop(core::Errc::NotFound, "CommandList::Swap");
    if (!in_image(targets.calc_gui_frame_time_rva)) {
      return stop(core::Errc::NotFound, "CalcGuiFrameTime");
    }
    if (!in_image(targets.get_tick_count_rva)) {
      return stop(core::Errc::NotFound, "CGameTime::GetTickCount");
    }
    auto h_swap = safetyhook::InlineHook::create(image.data() + targets.cmd_swap_rva,
                                                 reinterpret_cast<void*>(&cmd_swap_detour),
                                                 safetyhook::InlineHook::StartDisabled);
    if (!h_swap) return stop(core::Errc::BadValue, "CommandList::Swap hook could not be created");
    auto h_ticks = safetyhook::InlineHook::create(image.data() + targets.get_tick_count_rva,
                                                  reinterpret_cast<void*>(&tick_count_detour),
                                                  safetyhook::InlineHook::StartDisabled);
    if (!h_ticks) {
      return stop(core::Errc::BadValue, "CGameTime::GetTickCount hook could not be created");
    }
    auto h_gui =
        safetyhook::MidHook::create(image.data() + targets.calc_gui_frame_time_rva,
                                    on_calc_gui_frame_time, safetyhook::MidHook::StartDisabled);
    if (!h_gui) return stop(core::Errc::BadValue, "CalcGuiFrameTime hook could not be created");

    // Never destroyed: the Simulation Thread may still read it after a deactivation.
    static auto* stepper = new mf3::sync::TickStepper(  // NOLINT(cppcoreguidelines-owning-memory)
        mf3::sync::TickStepperConfig{.max_steps_per_batch = max_steps_per_batch});
    stepper->disengage();
    g_tick.swaps.store(0, std::memory_order_relaxed);
    g_tick.overrides.store(0, std::memory_order_relaxed);
    g_tick.skipped_batches.store(0, std::memory_order_relaxed);
    g_tick.first_batches.store(0, std::memory_order_relaxed);
    g_tick.tick_count_reads.store(0, std::memory_order_relaxed);
    g_tick.gui_frame_pins.store(0, std::memory_order_relaxed);
    g_tick.adds_off_thread.store(0, std::memory_order_relaxed);
    g_tick.add_thread_logged.store(false, std::memory_order_relaxed);
    g_tick.swap_thread_id.store(0, std::memory_order_relaxed);
    g_tick.last_batch_generation.store(0, std::memory_order_relaxed);
    g_tick.anchor_generation.store(0, std::memory_order_relaxed);
    g_tick.swap_hook = std::move(*h_swap);
    g_tick.tick_count_hook = std::move(*h_ticks);
    g_tick.gui_frame_hook = std::move(*h_gui);
    g_tick.stepper.store(stepper, std::memory_order_release);
    g_tick.active.store(true, std::memory_order_release);
    const bool enabled = g_tick.swap_hook.enable().has_value() &&
                         g_tick.tick_count_hook.enable().has_value() &&
                         g_tick.gui_frame_hook.enable().has_value();
    if (!enabled) {
      g_tick.active.store(false, std::memory_order_release);
      g_tick.stepper.store(nullptr, std::memory_order_release);
      g_tick.gui_frame_hook = safetyhook::MidHook{};
      g_tick.tick_count_hook = safetyhook::InlineHook{};
      g_tick.swap_hook = safetyhook::InlineHook{};
      return stop(core::Errc::BadValue, "hooks could not be enabled");
    }
    set_sim_step_override(tick_step_override);
    logf(log,
         "det_tick_step ACTIVE: swap=0x%x calc_gui_frame_time=0x%x get_tick_count=0x%x "
         "max_steps_per_batch=%u (world free until a session engages the stepper)",
         targets.cmd_swap_rva, targets.calc_gui_frame_time_rva, targets.get_tick_count_rva,
         static_cast<unsigned>(max_steps_per_batch));
    return {};
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_tick_step_hook() noexcept {
  try {
    const std::lock_guard lock(g_tick.mutex);
    if (g_sim.step_override.load(std::memory_order_acquire) == tick_step_override) {
      set_sim_step_override(nullptr);
    }
    g_tick.active.store(false, std::memory_order_release);
    if (auto* stepper = g_tick.stepper.exchange(nullptr, std::memory_order_acq_rel);
        stepper != nullptr) {
      stepper->disengage();
    }
    g_tick.anchor_generation.store(0, std::memory_order_release);
    g_tick.gui_frame_hook = safetyhook::MidHook{};
    g_tick.tick_count_hook = safetyhook::InlineHook{};
    g_tick.swap_hook = safetyhook::InlineHook{};
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool tick_step_hook_active() noexcept { return g_tick.active.load(std::memory_order_acquire); }

mf3::sync::TickStepper* active_tick_stepper() noexcept {
  if (!g_tick.active.load(std::memory_order_acquire)) return nullptr;
  return g_tick.stepper.load(std::memory_order_acquire);
}

void tick_step_note_add_thread() noexcept {
  if (engaged_tick_stepper() == nullptr) return;
  const std::uint32_t swap_tid = g_tick.swap_thread_id.load(std::memory_order_acquire);
  const auto tid = static_cast<std::uint32_t>(GetCurrentThreadId());
  if (swap_tid == 0 || tid == swap_tid) return;
  g_tick.adds_off_thread.fetch_add(1, std::memory_order_relaxed);
  if (!g_tick.add_thread_logged.exchange(true, std::memory_order_acq_rel) &&
      g_sim.log != nullptr) {
    const DWORD last_error = GetLastError();
    logf(g_sim.log,
         "tick_step: CommandList::Add on thread %u, Swap runs on thread %u (no lock in "
         "CommandList; logged once)",
         static_cast<unsigned>(tid), static_cast<unsigned>(swap_tid));
    SetLastError(last_error);
  }
}

TickStepHookStats tick_step_hook_stats() noexcept {
  return {
      .swaps = g_tick.swaps.load(std::memory_order_relaxed),
      .overrides = g_tick.overrides.load(std::memory_order_relaxed),
      .skipped_batches = g_tick.skipped_batches.load(std::memory_order_relaxed),
      .first_batches = g_tick.first_batches.load(std::memory_order_relaxed),
      .tick_count_reads = g_tick.tick_count_reads.load(std::memory_order_relaxed),
      .gui_frame_pins = g_tick.gui_frame_pins.load(std::memory_order_relaxed),
      .adds_off_thread = g_tick.adds_off_thread.load(std::memory_order_relaxed),
  };
}

// ===========================================================================
// Hook 3 public API
// ===========================================================================

core::Result<FreeIdSortTargets> activate_free_id_sort_hook(std::span<std::byte> image, LogFn log,
                                                           const char** failed_step_out) noexcept {
  const auto stop = [&](core::Errc error, const char* step) -> core::Result<FreeIdSortTargets> {
    const auto reason = core::to_string(error);
    logf(log, "det_free_id_sort DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()),
         reason.data());
    static_cast<void>(fail_step(failed_step_out, error, step));
    return core::fail(error);
  };
  try {
    const std::lock_guard lock(g_free_id_sort.mutex);
    if (g_free_id_sort.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    const char* step = "image";
    const auto targets = resolve_free_id_sort_targets(image, &step);
    if (!targets) return stop(targets.error(), step);

    auto hook = safetyhook::InlineHook::create(image.data() + targets->insert_rva,
                                               reinterpret_cast<void*>(&free_id_insert_detour),
                                               safetyhook::InlineHook::StartDisabled);
    if (!hook) return stop(core::Errc::BadValue, "hook could not be created");

    g_free_id_sort.insert_calls.store(0, std::memory_order_relaxed);
    g_free_id_sort.sorted_batches.store(0, std::memory_order_relaxed);
    g_free_id_sort.sorted_ids.store(0, std::memory_order_relaxed);
    g_free_id_sort.insert_hook = std::move(*hook);
    g_free_id_sort.active.store(true, std::memory_order_release);
    if (!g_free_id_sort.insert_hook.enable()) {
      g_free_id_sort.active.store(false, std::memory_order_release);
      g_free_id_sort.insert_hook = safetyhook::InlineHook{};
      return stop(core::Errc::BadValue, "hook could not be enabled");
    }
    logf(log, "det_free_id_sort ACTIVE: end_mod=0x%x insert=0x%x call=0x%x",
         targets->end_modification_rva, targets->insert_rva, targets->insert_call_rva);
    return *targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_free_id_sort_hook() noexcept {
  try {
    const std::lock_guard lock(g_free_id_sort.mutex);
    g_free_id_sort.active.store(false, std::memory_order_release);
    g_free_id_sort.insert_hook = safetyhook::InlineHook{};
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool free_id_sort_hook_active() noexcept {
  return g_free_id_sort.active.load(std::memory_order_acquire);
}

FreeIdSortStats free_id_sort_stats() noexcept {
  return {
      .insert_calls = g_free_id_sort.insert_calls.load(std::memory_order_relaxed),
      .sorted_batches = g_free_id_sort.sorted_batches.load(std::memory_order_relaxed),
      .sorted_ids = g_free_id_sort.sorted_ids.load(std::memory_order_relaxed),
  };
}

// ===========================================================================
// Hook 4 public API
// ===========================================================================

core::Result<GetLocalTimeTargets> activate_get_local_time_hook(
    std::span<std::byte> image, LogFn log, SimThreadPredicate is_sim_thread,
    SimUpdateCountReader read_update_count, bool with_localtime_utc,
    const char** failed_step_out) noexcept {
  const auto stop = [&](core::Errc error, const char* step) -> core::Result<GetLocalTimeTargets> {
    const auto reason = core::to_string(error);
    logf(log, "det_getlocaltime DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()),
         reason.data());
    static_cast<void>(fail_step(failed_step_out, error, step));
    return core::fail(error);
  };
  try {
    const std::lock_guard lock(g_get_local_time.mutex);
    if (g_get_local_time.active.load(std::memory_order_acquire)) {
      return stop(core::Errc::BadValue, "already active");
    }
    if (is_sim_thread == nullptr || read_update_count == nullptr) {
      return stop(core::Errc::BadValue, "null callback");
    }
    const char* step = "image";
    const auto targets = resolve_get_local_time_targets(image, &step);
    if (!targets) return stop(targets.error(), step);

    bool installed_localtime_utc = false;
    if (with_localtime_utc) {
      const auto local_utc = activate_os_localtime_utc(image, log, is_sim_thread);
      if (!local_utc) return stop(local_utc.error(), "os._localtime64 UTC");
      installed_localtime_utc = true;
    }

    auto hook = safetyhook::MidHook::create(image.data() + targets->post_call_rva,
                                            on_get_local_time_post_call,
                                            safetyhook::MidHook::StartDisabled);
    if (!hook) {
      if (installed_localtime_utc) deactivate_os_localtime_utc();
      return stop(core::Errc::BadValue, "hook could not be created");
    }

    g_get_local_time.applied.store(0, std::memory_order_relaxed);
    g_get_local_time.outside.store(0, std::memory_order_relaxed);
    g_get_local_time.no_counter.store(0, std::memory_order_relaxed);
    g_get_local_time.is_sim_thread.store(is_sim_thread, std::memory_order_release);
    g_get_local_time.read_update_count.store(read_update_count, std::memory_order_release);
    g_get_local_time.owns_localtime_utc = installed_localtime_utc;
    g_get_local_time.post_call_hook = std::move(*hook);
    g_get_local_time.active.store(true, std::memory_order_release);
    if (!g_get_local_time.post_call_hook.enable()) {
      g_get_local_time.active.store(false, std::memory_order_release);
      g_get_local_time.post_call_hook = safetyhook::MidHook{};
      g_get_local_time.is_sim_thread.store(nullptr, std::memory_order_release);
      g_get_local_time.read_update_count.store(nullptr, std::memory_order_release);
      if (installed_localtime_utc) {
        g_get_local_time.owns_localtime_utc = false;
        deactivate_os_localtime_utc();
      }
      return stop(core::Errc::BadValue, "hook could not be enabled");
    }

    logf(log,
         "det_getlocaltime ACTIVE: setup=0x%x reg=0x%x closure=0x%x impl=0x%x post_call=0x%x "
         "localtime_utc=%d",
         targets->setup_core_rva, targets->reg_rva, targets->closure_rva, targets->impl_rva,
         targets->post_call_rva, installed_localtime_utc ? 1 : 0);
    return *targets;
  } catch (...) {
    return stop(core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_get_local_time_hook() noexcept {
  try {
    const std::lock_guard lock(g_get_local_time.mutex);
    g_get_local_time.active.store(false, std::memory_order_release);
    g_get_local_time.post_call_hook = safetyhook::MidHook{};
    g_get_local_time.is_sim_thread.store(nullptr, std::memory_order_release);
    g_get_local_time.read_update_count.store(nullptr, std::memory_order_release);
    if (g_get_local_time.owns_localtime_utc) {
      g_get_local_time.owns_localtime_utc = false;
      deactivate_os_localtime_utc();
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool get_local_time_hook_active() noexcept {
  return g_get_local_time.active.load(std::memory_order_acquire);
}

GetLocalTimeStats get_local_time_stats() noexcept {
  return {
      .applied = g_get_local_time.applied.load(std::memory_order_relaxed),
      .outside = g_get_local_time.outside.load(std::memory_order_relaxed),
      .no_counter = g_get_local_time.no_counter.load(std::memory_order_relaxed),
  };
}

}  // namespace mf3::bridge
