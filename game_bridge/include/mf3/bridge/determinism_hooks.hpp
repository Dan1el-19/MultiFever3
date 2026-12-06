#pragma once

// Windows only: SafetyHook implementations of the four determinism hooks from
// PROGRESS.md section 6, each independently gated and fail-closed.

#include <cstdint>
#include <optional>
#include <span>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

namespace mf3::bridge {

// ---------------------------------------------------------------------------
// Hook 1: GameScriptSystem thread pool forced to 1 worker
// ---------------------------------------------------------------------------

struct ScriptPoolStats {
  std::uint64_t branch_overrides = 0;  // 1st _Thrd_hardware_concurrency (< 8 check)
  std::uint64_t count_overrides = 0;   // 2nd _Thrd_hardware_concurrency (max(1, n/2))
};

// Installs two post-call SafetyHook MidHooks inside GetGameScriptSystemPool
// (Option A of thread_pools_40444.md) so it always takes the dedicated pool
// branch with 1 worker, running script init/updates inline on Simulation Thread.
[[nodiscard]] core::Result<ScriptPoolTargets> activate_script_pool_hook(
    std::span<std::byte> image, LogFn log, std::uint32_t expected_update_rva = 0,
    const char** failed_step_out = nullptr) noexcept;

void deactivate_script_pool_hook() noexcept;
[[nodiscard]] bool script_pool_hook_active() noexcept;
[[nodiscard]] ScriptPoolStats script_pool_stats() noexcept;

// ---------------------------------------------------------------------------
// Hook 2: Simulation step (GameSim::Step / GetSpeed) + StartGameSim / StopGameSim
// ---------------------------------------------------------------------------

struct SimStepStats {
  std::uint64_t start_calls = 0;
  std::uint64_t stop_calls = 0;
  std::uint64_t loop_entries = 0;
  std::uint64_t loop_exits = 0;
  std::uint64_t step_calls = 0;
  std::uint64_t get_speed_sim_calls = 0;
  std::uint64_t get_speed_other_calls = 0;
  std::uint64_t read_failures = 0;
};

using SimStepOverrideFn = std::int32_t (*)(std::int32_t game_speed, const void* cgt) noexcept;
using WorldStoppedCallback = void (*)() noexcept;

// Hooks CGame::StartGameSim, CGame::StopGameSim, CGame::RunGameSimLoop,
// GameSim::Step, and CGameTime::GetSpeed (TLS-gated inside GameSim::Step) to
// capture the authoritative active CGameTime* per batch and read updateCount /
// gameTime via the game's own thin getters with zero hardcoded offsets.
[[nodiscard]] core::Result<SimStepTargets> activate_sim_step_hook(
    std::span<std::byte> image, LogFn log, const char** failed_step_out = nullptr) noexcept;

void deactivate_sim_step_hook() noexcept;
[[nodiscard]] bool sim_step_hook_active() noexcept;
[[nodiscard]] bool sim_step_is_simulation_thread() noexcept;
[[nodiscard]] std::uint32_t sim_step_thread_id() noexcept;

// On Simulation Thread inside GameSim::Step, reads live CGameTime::GetUpdateCount
// directly from the active batch's CGameTime*. On any other thread or outside
// GameSim::Step, returns the latest published atomic updateCount safely.
[[nodiscard]] std::optional<std::int64_t> sim_step_live_update_count() noexcept;
[[nodiscard]] std::optional<std::int64_t> sim_step_published_update_count() noexcept;
[[nodiscard]] SimStepWorldState sim_step_world_state() noexcept;
[[nodiscard]] SimStepStats sim_step_stats() noexcept;

void set_sim_step_world_stopped_callback(WorldStoppedCallback cb) noexcept;
void set_sim_step_override(SimStepOverrideFn fn) noexcept;

// ---------------------------------------------------------------------------
// Hook 3: Sorted free entity ID insertion in ecs::Engine::EndModification
// ---------------------------------------------------------------------------

struct FreeIdSortStats {
  std::uint64_t insert_calls = 0;
  std::uint64_t sorted_batches = 0;  // batches with > 1 element sorted
  std::uint64_t sorted_ids = 0;      // total IDs across sorted batches
};

// Hooks the single bulk-insert callee of ecs::Engine::EndModification and sorts
// `[first, last)` ascending in place before forwarding to the original deque insert.
[[nodiscard]] core::Result<FreeIdSortTargets> activate_free_id_sort_hook(
    std::span<std::byte> image, LogFn log, const char** failed_step_out = nullptr) noexcept;

void deactivate_free_id_sort_hook() noexcept;
[[nodiscard]] bool free_id_sort_hook_active() noexcept;
[[nodiscard]] FreeIdSortStats free_id_sort_stats() noexcept;

// ---------------------------------------------------------------------------
// Hook 4: api.util.getLocalTime simulation-thread time source
// ---------------------------------------------------------------------------

using SimThreadPredicate = bool (*)() noexcept;
using SimUpdateCountReader = std::optional<std::int64_t> (*)() noexcept;

struct GetLocalTimeStats {
  std::uint64_t applied = 0;
  std::uint64_t outside = 0;
  std::uint64_t no_counter = 0;
};

// Installs a post-call MidHook right after `_Xtime_get_ticks` inside
// `api.util.getLocalTime`. When `is_sim_thread()` is true and
// `read_update_count()` returns a non-negative counter, replaces `RAX` with
// `game_xtime_ticks(counter)`; otherwise leaves the real wall-clock value intact.
// When `with_localtime_utc` is true, atomically shares `_localtime64 -> _gmtime64`
// via `activate_os_localtime_utc` so `os.date("*t", api.util.getLocalTime())` is
// timezone- and DST-independent.
[[nodiscard]] core::Result<GetLocalTimeTargets> activate_get_local_time_hook(
    std::span<std::byte> image, LogFn log, SimThreadPredicate is_sim_thread,
    SimUpdateCountReader read_update_count, bool with_localtime_utc = true,
    const char** failed_step_out = nullptr) noexcept;

void deactivate_get_local_time_hook() noexcept;
[[nodiscard]] bool get_local_time_hook_active() noexcept;
[[nodiscard]] GetLocalTimeStats get_local_time_stats() noexcept;

}  // namespace mf3::bridge
