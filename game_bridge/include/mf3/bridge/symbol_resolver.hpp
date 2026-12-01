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

struct CommandAddTargets {
  std::uint32_t add_rva = 0;
  std::uint32_t lambda_rva = 0;  // CommandList::Add::<lambda_1>::operator()
  std::uint32_t callers = 0;     // functions calling Add directly
};

// A build in which Add has fewer callers than this is not trusted.
constexpr std::uint32_t kMinAddCallers = 20;

// `CommandList::Add`, found from the assertion string of the lambda it registers:
// string -> the lambda -> the one jump to it (a thunk) -> the one pointer to the
// thunk (invoker slot of a boost::function vtable) -> the one function taking the
// vtable's address -> its only caller -> its only caller = Add. Accepted only if
// Add has at least kMinAddCallers callers and a function that refers to the
// "Bulldozer.cpp" assertion path calls it.
// `image_base` is the address the absolute pointers in `image` refer to: the
// load address of a loaded module, the preferred base of an unrelocated file.
// On failure `failed_step` (optional) names the step that did not match.
// Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<CommandAddTargets> resolve_command_list_add(
    std::span<const std::byte> image, std::uint64_t image_base, const char** failed_step = nullptr);

}  // namespace mf3::bridge
