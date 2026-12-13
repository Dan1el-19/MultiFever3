#pragma once

// Portable main-menu `lua_load` prefix injection helpers (D-102, Task A).
// No Windows or SafetyHook dependencies so all logic is unit-tested on every CI platform.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mf3::bridge {

// Suffix of the menu entry chunk name matched by the lua_load detour.
inline constexpr std::string_view kMainMenuChunkSuffix = "gui/menu/main_menu.tl";
// Lua 5.2 binary bytecode header byte (LUA_SIGNATURE[0] = "\x1bLua").
inline constexpr std::uint8_t kLuaBytecodeSignature = 0x1BU;

// Start of the one-line outer chunk that the game's loader builds for a module (`local temp =
// require "<chunkname>" function data() return temp end`, 79 bytes for main_menu.tl in build
// 40444). It is loaded under the module's own chunk name just before the module itself, so it
// must not receive the prefix or the prefix would run twice per menu creation (probe M9).
inline constexpr std::string_view kLoaderStubStart = "local temp = require \"";

// Lua 5.2 `lua_Reader`: `const char* (*)(lua_State* L, void* ud, size_t* sz)`.
using LuaReaderFn = const char* (*)(void* lua_state, void* user_data, std::size_t* size);

// Fast-path chunk-name filter: true iff `chunkname` is non-null and ends with
// `kMainMenuChunkSuffix`. No heap allocation, no lock, noexcept.
[[nodiscard]] bool is_main_menu_chunk(const char* chunkname) noexcept;

// True when Lua 5.2 `lua_load` `mode` permits text chunks (nullptr defaults to "bt",
// otherwise 't' must be present). No allocation, no lock, noexcept.
[[nodiscard]] bool lua_load_mode_allows_text(const char* mode) noexcept;

// True when `chunkname` contains "gui/menu/" (used only in probe_menu=1 logging mode).
[[nodiscard]] bool is_menu_probe_chunk(const char* chunkname) noexcept;

// Stack-allocated state for wrapping a single `lua_load` invocation.
// On the first reader call, peeks the original reader's first block:
// - empty (nullptr or size == 0): passes through unchanged;
// - starts with 0x1B (cached bytecode): sets `skipped_bytecode` and passes through unchanged;
// - starts with `kLoaderStubStart` (Loader require stub): sets `skipped_stub` and passes through
//   unchanged;
// - text source and non-empty `prefix`: emits `prefix` first, then the peeked first block on the
//   second call, then forwards all remaining calls directly to `orig_reader`.
struct PrefixReaderState {
  LuaReaderFn orig_reader = nullptr;
  void* orig_data = nullptr;
  const char* prefix = nullptr;
  std::size_t prefix_len = 0;

  const char* first_buf = nullptr;
  std::size_t first_sz = 0;
  std::uint8_t stage = 0;  // 0 = peek, 1 = emit buffered first block, 2 = forward
  std::uint8_t first_byte = 0;
  bool has_first_byte = false;
  bool injected = false;
  bool skipped_bytecode = false;
  bool skipped_stub = false;
};

// Lua 5.2 `lua_Reader` wrapper driving `PrefixReaderState`.
// Intentionally not `noexcept` so any Lua `luaD_throw` C++ unwind from `orig_reader`
// propagates cleanly back to `lua_load`'s protected parser without calling std::terminate.
const char* menu_prefix_reader(void* lua_state, void* user_data, std::size_t* size);

// Production one-line Lua 5.2 prefix (zero newlines, zero globals) for `menu_tile=1`:
// requires `mf3_menu_1::/mf3_menu.lua` under pcall, restores `_ug_filePathRequireStack`
// and `_currentModIdTr` on failure, and calls `install(env)` under pcall.
[[nodiscard]] std::string_view menu_tile_prefix() noexcept;

// Log-only one-line Lua 5.2 prefix (zero newlines, zero globals) for probe M4
// (`menu_tile=1` + `probe_menu=1`): reports available globals/tables/IPC/require reachability
// via `auto.log:` (and `print`) without calling `install()` or leaving any side effects.
[[nodiscard]] std::string_view menu_probe_m4_prefix() noexcept;

}  // namespace mf3::bridge
