#pragma once

// Finds hook targets in a mapped PE image at runtime: no offsets, no byte
// signatures. Every lookup must match exactly one candidate (fail-closed).
// Portable on purpose, so it is tested on every CI platform.

#include <cstddef>
#include <cstdint>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::bridge {

struct MakeSeedTargets {
  std::uint32_t makeseed_rva = 0;
  std::uint32_t lua_newstate_rva = 0;
};

// Lua 5.2 `makeseed`: among the functions calling the imported `_time64`, the
// short one that has exactly one direct call site and takes the address of the
// calling function (it mixes &lua_newstate into the seed).
// `image` is the module as mapped by the loader (offset == RVA).
// Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<MakeSeedTargets> resolve_makeseed(std::span<const std::byte> image);

}  // namespace mf3::bridge
