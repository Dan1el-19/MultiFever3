#pragma once

// Portable pieces of the four determinism hooks (PROGRESS.md section 6) and
// the process-wide fail-closed Host/Join block registry:
// - Host/Join block registry: records why a requested determinism hook failed
//   to resolve or activate so Host/Join refuses to start.
// - sort_free_id_range: canonical ascending int32_t sort for EndModification.
// - game_xtime_ticks: deterministic 100-ns Unix epoch ticks from updateCount.
// - synthetic_tick_count: tickCount derived from updateCount (per-tick stepping).
// - SimStepWorldState: portable snapshot of the simulation step & lifecycle.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/core/types.hpp"

namespace mf3::bridge {

// 100-nanosecond ticks per second returned by MSVCP140::_Xtime_get_ticks.
inline constexpr std::uint64_t kXtimeTicksPerSecond = 10'000'000ULL;

// Portable snapshot of world lifecycle and simulation counters from Hook 2.
struct SimStepWorldState {
  bool available = false;
  bool world_active = false;
  std::uint64_t world_generation = 0;
  std::uint64_t world_stop_count = 0;
  std::uint64_t step_calls = 0;
  std::optional<std::int64_t> update_count;
  std::optional<std::int64_t> game_time;
};

// Records a fail-closed failure for a determinism hook; thread-safe and never
// throws. Subsequent Host/Join attempts must refuse until process exit (or
// test reset).
void record_host_join_block(std::string_view hook, std::string_view step,
                            core::Errc error) noexcept;

// Returns the accumulated fail-closed reason when any determinism hook failed
// to activate, or std::nullopt when Host/Join is allowed.
[[nodiscard]] std::optional<std::string> host_join_block_reason();

// Resets the fail-closed block state (for unit tests only).
void clear_host_join_block_for_test();

// Sorts `[first, last)` ascending in place. Fast-paths empty, null, invalid,
// and single-element ranges without touching memory. Returns the number of
// elements in the range when sorted (> 1), or 0 on the fast path.
std::size_t sort_free_id_range(std::int32_t* first, std::int32_t* last) noexcept;

// Deterministic 100-ns Unix epoch ticks matching `game_unix_time(update_count)`
// for `api.util.getLocalTime`. Clamps negative epoch values to 0.
[[nodiscard]] std::uint64_t game_xtime_ticks(std::uint64_t update_count) noexcept;

// Synthetic CGameTime tickCount under per-tick stepping (D-161): `anchor_ticks` +
// (`update_count` - `anchor_updates`), clamped to [0, INT32_MAX]. The anchors are the world's
// tickCount and updateCount at its first GameSim::Step.
[[nodiscard]] std::int32_t synthetic_tick_count(std::int64_t anchor_ticks,
                                                std::int64_t anchor_updates,
                                                std::int64_t update_count) noexcept;

}  // namespace mf3::bridge
