#pragma once

// Finds hook targets in a mapped PE image at runtime: no offsets, no byte
// signatures. Every lookup must match exactly one candidate (fail-closed).
// Portable on purpose, so it is tested on every CI platform.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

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

// Where `os.clock`, `os.time`, `os.date` and `os.getenv` of the Lua scripts get their
// values, as the call sites inside the game's own `os` functions. The hooks replace
// the result of a call; nothing outside these functions is touched.
struct CallSites {
  static constexpr std::size_t kMax = 4;
  std::array<std::uint32_t, kMax> rva{};  // of the call instruction
  std::uint32_t count = 0;

  [[nodiscard]] std::span<const std::uint32_t> sites() const noexcept {
    return std::span(rva).first(count);
  }
};

struct OsTimeTargets {
  // The functions behind the entries of the `os` table (luaL_Reg: name, function).
  std::uint32_t os_clock = 0;
  std::uint32_t os_time = 0;
  std::uint32_t os_date = 0;
  std::uint32_t os_getenv = 0;
  // The function `os_date` calls for the local calendar (it calls `_localtime64`).
  std::uint32_t local_time = 0;
  CallSites clock;                // `call [clock]` in os_clock
  CallSites time_in_time;         // `call [_time64]` in os_time (no argument)
  CallSites mktime;               // `call [_mktime64]` in os_time (a table argument)
  CallSites time_in_date;         // `call [_time64]` in os_date (no time argument)
  CallSites strftime;             // `call [strftime]` in os_date
  CallSites local;                // `call [_localtime64]` in local_time
  CallSites getenv;               // `call rel32` in os_getenv to the function that calls `getenv`
  std::uint32_t gmtime_slot = 0;  // IAT slot of `_gmtime64`: the UTC twin of `_localtime64`
};

// The `os` library of the game's Lua VM is the standard one (Lua 5.2 luaL_Reg table of
// `clock`, `date`, `difftime`, `execute`, ..., `time`, `tmpname`, ended by a null
// entry, in a data section). The table is found by its strings: the one table that has
// at least the five names the hooks need, every function pointer in code. In those
// functions the call sites are found by the imports they call (`clock`, `_time64`,
// `_mktime64`, `strftime`, `_localtime64`, `getenv`): at least one and at most
// CallSites::kMax of each kind, all of them are returned. `local_time` is the one
// function `os_date` calls that calls `_localtime64`, and `os_date` is its only caller.
// `image_base` is the address the absolute pointers in `image` refer to.
// Errors: BadValue (not a PE32+ image), NotFound, Ambiguous.
[[nodiscard]] core::Result<OsTimeTargets> resolve_os_time_targets(
    std::span<const std::byte> image, std::uint64_t image_base, const char** failed_step = nullptr);

// Hook 1 (thread_pools_40444.md): GetGameScriptSystemPool and the two
// `_Thrd_hardware_concurrency` call sites inside it so the script pool is forced
// to a single worker on first world load.
struct ScriptPoolTargets {
  std::uint32_t pool_fn_rva = 0;     // GetGameScriptSystemPool
  std::uint32_t tp_ctor_rva = 0;     // ThreadPool::ThreadPool
  std::uint32_t hwc_call_1_rva = 0;  // 1st call to _Thrd_hardware_concurrency
  std::uint32_t hwc_post_1_rva = 0;  // instruction right after hwc_call_1_rva
  std::uint32_t hwc_call_2_rva = 0;  // 2nd call to _Thrd_hardware_concurrency
  std::uint32_t hwc_post_2_rva = 0;  // instruction right after hwc_call_2_rva
};

// Resolves GetGameScriptSystemPool via "GameScriptSystem Pool", verifies
// exactly two callers (including `expected_update_rva` when non-zero), locates
// ThreadPool::ThreadPool and _Thrd_hardware_concurrency, and verifies exact
// call counts (2 and 1) and non-overlapping hook windows. Errors: BadValue,
// NotFound, Ambiguous.
[[nodiscard]] core::Result<ScriptPoolTargets> resolve_script_pool_targets(
    std::span<const std::byte> image, std::uint32_t expected_update_rva = 0,
    const char** failed_step = nullptr);

// Hook 2 (loop_state_ptr_40444.md): simulation loop, batch step, zero-offset
// CGameTime getters, and StartGameSim/StopGameSim world lifecycle boundaries.
struct SimStepTargets {
  std::uint32_t sim_loop_rva = 0;          // CGame::RunGameSimLoop
  std::uint32_t sync_rva = 0;              // CGame::Sync
  std::uint32_t sim_step_rva = 0;          // GameSim::Step
  std::uint32_t get_speed_rva = 0;         // CGameTime::GetSpeed
  std::uint32_t get_speed_call_rva = 0;    // unique CALL GetSpeed inside GameSim::Step
  std::uint32_t get_update_count_rva = 0;  // CGameTime::GetUpdateCount
  std::uint32_t get_game_time_rva = 0;     // CGameTime::GetGameTime
  std::uint32_t replicate_rva = 0;         // GameState::Replicate
  std::uint32_t start_sim_rva = 0;         // CGame::StartGameSim
  std::uint32_t stop_sim_rva = 0;          // CGame::StopGameSim
  std::uint32_t cmd_swap_rva = 0;          // CommandList::Swap (called by CGame::Sync)
};

// Resolves all simulation-step and world-lifecycle targets with exact
// uniqueness (count == 1 at every step). Errors: BadValue, NotFound, Ambiguous.
[[nodiscard]] core::Result<SimStepTargets> resolve_sim_step_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

// Hook 2b (D-161, docs/re_notes/tick_step_40444.md): per-tick stepping on top of hook 2.
struct TickStepTargets {
  std::uint32_t cmd_swap_rva = 0;             // CommandList::Swap (post-call hook)
  std::uint32_t calc_gui_frame_time_rva = 0;  // `anonymous-namespace'::CalcGuiFrameTime
  std::uint32_t get_tick_count_rva = 0;       // CGameTime::GetTickCount
};

// Strings of [STAT] callers of CGameTime::GetTickCount (tick_step_40444.md §5.2). That each
// string sits in the calling function is [HYPOTHESIS]; an absent string is skipped.
inline constexpr std::array<const char*, 2> kTickCountAnchors{"ecs::LandVehicleMoveSystem::Update2",
                                                              "ecs::AccountSystem::Update2"};

// Diagnostics of the GetTickCount step, filled as far as the resolution got: the function of
// each anchor (0 = string absent), the callees all present anchors share that call
// GetComponent<GameTime> (known accessors removed), and those of plain accessor shape.
struct TickCountProbe {
  std::array<std::uint32_t, kTickCountAnchors.size()> anchor_rvas{};
  std::vector<std::uint32_t> shared;
  std::vector<std::uint32_t> accessors;
};

// One line for the log: "anchors=<rva|absent>,... shared=[...] accessors=[...]" (RVAs in hex).
[[nodiscard]] std::string describe_tick_count_probe(const TickCountProbe& probe);

// Resolves the hook 2 targets first (resolve_sim_step_targets), then:
// - CalcGuiFrameTime: its own string (count == 1), a direct callee of CGame::Sync [STAT];
// - CGameTime::GetTickCount: among the callees shared by every present anchor of
//   kTickCountAnchors (string count == 1 each, at least one present) that call the
//   GetComponent<GameTime> getter, other than GetUpdateCount, GetGameTime and GetSpeed, the
//   unique one whose only direct callee is that getter (plain accessor shape).
// Errors: BadValue, NotFound, Ambiguous. `probe` (optional) receives the GetTickCount
// candidates, also on failure, for the log and mf3_resolve_check.
[[nodiscard]] core::Result<TickStepTargets> resolve_tick_step_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr,
    TickCountProbe* probe = nullptr);

// Hook 3 (free_id_queue_40444.md): ecs::Engine free-ID queue bulk insert inside
// EndModification (`std::deque<int32_t>::insert`, binary-wide caller count == 1).
struct FreeIdSortTargets {
  std::uint32_t add_entity_rva = 0;        // ecs::Engine::AddEntity
  std::uint32_t remove_entity_rva = 0;     // ecs::Engine::RemoveEntity
  std::uint32_t end_modification_rva = 0;  // ecs::Engine::EndModification
  std::uint32_t insert_rva = 0;            // std::deque<int32_t>::insert
  std::uint32_t insert_call_rva = 0;       // unique CALL site inside EndModification
};

// Resolves AddEntity, RemoveEntity, EndModification, and the unique
// single-caller bulk-insert helper called inside EndModification. Errors:
// BadValue, NotFound, Ambiguous.
[[nodiscard]] core::Result<FreeIdSortTargets> resolve_free_id_sort_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

// Hook 4 (getlocaltime_40444.md): api.util.getLocalTime implementation and the
// instruction immediately following CALL _Xtime_get_ticks inside it.
struct GetLocalTimeTargets {
  std::uint32_t setup_core_rva = 0;  // SetupCoreInterface
  std::uint32_t reg_rva = 0;         // LuaBridge registration template for getLocalTime
  std::uint32_t closure_rva = 0;     // "__call" C closure
  std::uint32_t impl_rva = 0;        // getLocalTime_impl body
  std::uint32_t xtime_call_rva = 0;  // CALL _Xtime_get_ticks inside impl_rva
  std::uint32_t post_call_rva = 0;   // instruction right after xtime_call_rva
};

// Resolves getLocalTime from SetupCoreInterface through its LuaBridge
// registration template and __call closure to its _Xtime_get_ticks call site
// and post-call MidHook site. Errors: BadValue, NotFound, Ambiguous.
[[nodiscard]] core::Result<GetLocalTimeTargets> resolve_get_local_time_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

// Lua 5.2 `lua_load(L, reader, data, chunkname, mode)` for main-menu prefix
// injection (docs/re_notes/menu_lua_load_40444.md section 6):
// "reader function must return a string" -> generic_reader -> unique LEA in
// luaB_load (cross-checked with "=(load)") -> first `call rel32` after that LEA
// -> lua_load (verified to have exactly kExpectedCallers direct callers).
struct LuaLoadTargets {
  static constexpr std::uint32_t kExpectedCallers = 4;
  std::uint32_t lua_load_rva = 0;        // lua_load
  std::uint32_t lua_b_load_rva = 0;      // luaB_load
  std::uint32_t generic_reader_rva = 0;  // generic_reader
  std::uint32_t lua_load_call_rva = 0;   // `call lua_load` site inside luaB_load
  std::uint32_t callers = 0;             // direct caller count (verified == kExpectedCallers)
};

// Resolves `lua_load` with exact uniqueness (`count == 1` at every step plus the
// four-callers sanity check). Errors: BadValue, NotFound, Ambiguous.
[[nodiscard]] core::Result<LuaLoadTargets> resolve_lua_load_targets(
    std::span<const std::byte> image, const char** failed_step = nullptr);

}  // namespace mf3::bridge
