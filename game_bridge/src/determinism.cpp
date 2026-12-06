#include "mf3/bridge/determinism.hpp"

#include <algorithm>
#include <mutex>
#include <string>

#include "mf3/bridge/os_time.hpp"

namespace mf3::bridge {
namespace {

struct BlockState {
  std::mutex mutex;
  bool blocked = false;
  std::string reason;
};

BlockState& block_state() {
  static BlockState state;
  return state;
}

}  // namespace

void record_host_join_block(std::string_view hook, std::string_view step,
                            core::Errc error) noexcept {
  try {
    BlockState& state = block_state();
    const std::scoped_lock lock(state.mutex);
    state.blocked = true;
    const std::string_view err = core::to_string(error);
    if (!state.reason.empty()) state.reason += "; ";
    state.reason += hook;
    if (!step.empty()) {
      state.reason += ": ";
      state.reason += step;
    }
    state.reason += " (";
    state.reason += err;
    state.reason += ')';
  } catch (...) {
    // Still mark blocked even if string allocation failed.
    try {
      BlockState& state = block_state();
      const std::scoped_lock lock(state.mutex);
      state.blocked = true;
    } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept fallback
    }
  }
}

std::optional<std::string> host_join_block_reason() {
  BlockState& state = block_state();
  const std::scoped_lock lock(state.mutex);
  if (!state.blocked) return std::nullopt;
  if (state.reason.empty()) return std::string("determinism hook activation failed");
  return state.reason;
}

void clear_host_join_block_for_test() {
  BlockState& state = block_state();
  const std::scoped_lock lock(state.mutex);
  state.blocked = false;
  state.reason.clear();
}

std::size_t sort_free_id_range(std::int32_t* first, std::int32_t* last) noexcept {
  if (first == nullptr || last == nullptr || last <= first) return 0;
  const auto count = static_cast<std::size_t>(last - first);
  if (count <= 1) return 0;
  std::sort(first, last);
  return count;
}

std::uint64_t game_xtime_ticks(std::uint64_t update_count) noexcept {
  const std::int64_t unix_sec = game_unix_time(update_count);
  if (unix_sec <= 0) return 0;
  return static_cast<std::uint64_t>(unix_sec) * kXtimeTicksPerSecond;
}

}  // namespace mf3::bridge
