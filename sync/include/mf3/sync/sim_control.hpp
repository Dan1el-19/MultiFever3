#pragma once

// Mapping of the game's speed command (CmdData::GameSetSpeed, variant 17) onto
// the protocol's pause / speed state (SIM_CONTROL_REQ, docs/PROTOCOL.md §3.2).

#include <cstdint>
#include <optional>

namespace mf3::sync {

struct SimTarget {
  bool paused = false;
  std::uint8_t speed = 1;  // valid when !paused; one of 1, 2, 4

  friend bool operator==(const SimTarget&, const SimTarget&) = default;
};

// speedup 0 is taken as pause **[DO WERYFIKACJI w grze]**. The protocol knows only the
// speeds 1, 2 and 4; any other value has no mapping (the command is dropped with a
// diagnostic instead of executing locally and desyncing).
[[nodiscard]] constexpr std::optional<SimTarget> sim_target_from_speedup(
    std::int64_t speedup) noexcept {
  switch (speedup) {
    case 0:
      return SimTarget{.paused = true, .speed = 0};
    case 1:
    case 2:
    case 4:
      return SimTarget{.paused = false, .speed = static_cast<std::uint8_t>(speedup)};
    default:
      return std::nullopt;
  }
}

}  // namespace mf3::sync
