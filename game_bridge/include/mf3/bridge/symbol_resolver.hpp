#pragma once

// Finds hook targets in a mapped PE image at runtime: no offsets, no byte
// signatures. Every lookup must match exactly one candidate (fail-closed).
// Portable on purpose, so it is tested on every CI platform.

#include <array>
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

// Where the game runs the update of one game script, and where it creates the
// Lua state (with its random generator) of a thread. Diagnostics only.
struct ScriptTargets {
  std::uint32_t update_rva = 0;          // GameScriptSystem::Update (virtual)
  std::uint32_t script_update_rva = 0;   // runs one script; called once per script
  std::uint32_t random_install_rva = 0;  // installs math.random and randomseed in a state
};

// script_update: the one caller of "ResTypeRep<struct GameScriptDesc,int>::
// FindExisting" that has a single caller, with a single caller, which refers to
// framework/core/ThreadPool.h; its only caller is Update. random_install: the
// one function that refers to both the strings "random" and "randomseed".
// Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<ScriptTargets> resolve_script_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

// How to read the game's simulation counter (GameTime.updateCount) natively.
struct GameTimeTargets {
  std::uint32_t changed_rva = 0;  // CGameTime::GameTimeChanged (this in rcx, every change)
  std::uint32_t getter_rva = 0;   // (engine, entity) -> pointer to the GameTime component
};

// changed: the one function that refers to "CGameTime::GameTimeChanged". getter:
// the function both it and the one that refers to "CGameTime::GetDate" call first.
// Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<GameTimeTargets> resolve_game_time_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

// Where the experimental reseeding of the Lua random generators hooks in: the
// functions that call a script callback, and the two closures installed as
// math.random and math.randomseed.
struct ReseedTargets {
  static constexpr std::size_t kMaxCallbacks = 16;
  // The build the reseeding was written for has exactly this many callback
  // functions (docs/re_notes/command_layer_40444.md); any other count is refused.
  static constexpr std::uint32_t kExpectedCallbacks = 9;
  std::array<std::uint32_t, kMaxCallbacks> callbacks{};
  std::uint32_t callback_count = 0;
  std::uint32_t random_call_rva = 0;       // _Do_call of the math.random closure
  std::uint32_t random_seed_call_rva = 0;  // _Do_call of the math.randomseed closure
};

// callbacks: exactly kExpectedCallbacks functions that refer to
// "UseFunctionAndCallScriptCreateParamFn" and call at least two functions that refer to
// ScriptRep.cpp. The closures: in the installer, the vtable taken just before each of the strings
// "random" and "randomseed" (a vtable has RTTI), slot 2. `image_base` is the address the absolute
// pointers in `image` refer to. Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<ReseedTargets> resolve_reseed_targets(
    std::span<const std::byte> image, std::uint64_t image_base, const ScriptTargets& scripts,
    const char** failed_step = nullptr);

}  // namespace mf3::bridge
