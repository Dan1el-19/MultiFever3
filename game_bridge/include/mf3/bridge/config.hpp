#pragma once

// mf3\config.txt: the switches of the diagnostics and of the experiments of the
// bridge. Everything is off unless it is switched on explicitly; a missing,
// unreadable, oversized or malformed file therefore means "off".
//
// Format: one `key=value` per line, `#` or `;` at the start of a line begins a
// comment. A switch is on only when its value is exactly `1`. Unknown keys are
// ignored; for a repeated key the last line counts.

#include <cstddef>
#include <string_view>

namespace mf3::bridge {

// A longer file is not read at all.
constexpr std::size_t kMaxConfigBytes = 4096;

struct BridgeConfig {
  bool log_commands = false;  // log_commands=1: hook CommandList::Add, write commands.log
  bool log_scripts = false;   // log_scripts=1: hook the script update, log threads and scripts
  bool reseed = false;        // reseed=1: EXPERIMENTAL, writes the Lua random generators

  [[nodiscard]] bool any() const noexcept { return log_commands || log_scripts || reseed; }
};

// All switches off for a text longer than kMaxConfigBytes.
[[nodiscard]] BridgeConfig parse_config(std::string_view text) noexcept;

}  // namespace mf3::bridge
