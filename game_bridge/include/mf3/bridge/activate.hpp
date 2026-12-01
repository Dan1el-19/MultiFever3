#pragma once

// Windows only: resolves the targets in a loaded module and installs the hooks,
// all or nothing (fail-closed).

#include <cstddef>
#include <cstdint>
#include <span>

#include "mf3/bridge/symbol_resolver.hpp"

namespace mf3::bridge {

// Fixed seed of the proof of concept; v1 will take HELLO_ACCEPT.lua_seed.
inline constexpr std::uint32_t kPocSeed = 0x4D463321;

using LogFn = void (*)(const char* line) noexcept;

// Hooks `makeseed` of `image` (a module mapped in this process) so that every
// new Lua state gets `seed`. On any error nothing is hooked. Succeeds at most
// once per process.
[[nodiscard]] core::Result<MakeSeedTargets> activate(std::span<std::byte> image, std::uint32_t seed,
                                                     LogFn log) noexcept;

}  // namespace mf3::bridge
