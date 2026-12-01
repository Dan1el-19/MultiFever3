#pragma once

// The few fields of a package's mod.json that the mod set needs. Everything else in the
// file is skipped (validated as JSON, not interpreted). Portable, no game headers.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "mf3/core/types.hpp"

namespace mf3::bridge {

// A longer mod.json is not read at all.
constexpr std::size_t kMaxModJsonBytes = 1U << 20;
// Deeper nesting of arrays/objects is rejected.
constexpr int kMaxModJsonDepth = 64;

struct ModJson {
  std::string mod_id;          // "modId": required, non-empty string
  std::uint32_t revision = 0;  // "revision": non-negative integer; 0 when absent
  bool auto_activate = false;  // "autoActivate": true for the DLC of build 40444
};

// Errors: BadValue (not JSON, top level is not an object, modId missing/empty/not a
// string, revision not a u32 integer, autoActivate not a boolean, bad escape),
// TooLarge (too long or too deep), TrailingBytes (data after the object).
[[nodiscard]] mf3::core::Result<ModJson> parse_mod_json(std::string_view text);

}  // namespace mf3::bridge
