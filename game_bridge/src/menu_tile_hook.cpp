#include "mf3/bridge/menu_tile_hook.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <safetyhook.hpp>
#include <string_view>
#include <utility>

#include "mf3/bridge/menu_tile.hpp"

namespace mf3::bridge {
namespace {

constexpr std::uint64_t kProbeWindowMs = 60'000;
constexpr std::size_t kMaxTrackedStates = 64;
constexpr std::uint64_t kMaxProbeLines = 200;

template <class... Args>
void logf(LogFn log, const char* format, Args... args) noexcept {
  if (log == nullptr) return;
  std::array<char, 320> line{};
  static_cast<void>(std::snprintf(line.data(), line.size(), format, args...));
  log(line.data());
}

core::Result<LuaLoadTargets> fail_step(LogFn log, const char** failed_step_out, core::Errc error,
                                       const char* step) noexcept {
  const auto reason = core::to_string(error);
  logf(log, "menu_tile DISABLED: %s (%.*s)", step, static_cast<int>(reason.size()), reason.data());
  if (failed_step_out != nullptr) *failed_step_out = step;
  return core::fail(error);
}

bool prologue_looks_hooked(std::span<const std::byte> image, std::uint32_t rva) noexcept {
  if (rva + 2U > image.size()) return false;
  const auto b0 = std::to_integer<std::uint8_t>(image[rva]);
  const auto b1 = std::to_integer<std::uint8_t>(image[rva + 1U]);
  // Near JMP rel32 (E9) or indirect RIP-relative JMP (FF 25) at function entry indicates
  // another inline hook is already installed on lua_load.
  return b0 == 0xE9U || (b0 == 0xFFU && b1 == 0x25U);
}

bool game_dir_has_file(const wchar_t* filename) noexcept {
  std::array<wchar_t, 1024> path{};
  const DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (len == 0 || len >= path.size()) return false;
  wchar_t* slash = std::wcsrchr(path.data(), L'\\');
  if (slash == nullptr) return false;
  slash[1] = L'\0';
  const std::size_t dir_len = static_cast<std::size_t>((slash + 1) - path.data());
  const std::size_t name_len = std::wcslen(filename);
  if (dir_len + name_len + 1U > path.size()) return false;
  std::wmemcpy(path.data() + dir_len, filename, name_len + 1U);
  const DWORD attrs = GetFileAttributesW(path.data());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

struct MenuTileState {
  std::mutex lifecycle_mutex;
  std::atomic<bool> active{false};
  std::atomic<bool> probe_mode{false};
  std::atomic<MenuTileHookMode> mode{MenuTileHookMode::Inject};
  std::atomic<std::uint64_t> armed_tick_ms{0};
  LogFn log = nullptr;

  std::atomic<std::uint64_t> main_menu_hits{0};
  std::atomic<std::uint64_t> injected{0};
  std::atomic<std::uint64_t> skipped_bytecode{0};
  std::atomic<std::uint64_t> skipped_stub{0};
  std::atomic<std::uint64_t> skipped_mode{0};
  std::atomic<std::uint64_t> probe_chunks{0};
  std::atomic<std::uint64_t> probe_states{0};

  // Probe-only state tracking (never touched when probe_mode == false).
  std::mutex probe_mutex;
  std::array<const void*, kMaxTrackedStates> seen_states{};
  std::size_t seen_state_count = 0;
  std::uint64_t probe_lines_logged = 0;

  safetyhook::InlineHook lua_load_hook;
};

MenuTileState g_menu;

std::uint64_t elapsed_ms_since_arm() noexcept {
  const std::uint64_t start = g_menu.armed_tick_ms.load(std::memory_order_relaxed);
  const std::uint64_t now = GetTickCount64();
  return now >= start ? (now - start) : 0;
}

void record_probe_observation(void* lua_state, const char* chunkname, const char* mode,
                              const PrefixReaderState* peek, int rc) noexcept {
  const std::uint64_t t_ms = elapsed_ms_since_arm();
  if (t_ms > kProbeWindowMs) return;

  bool is_new_state = false;
  std::size_t state_index = 0;
  bool should_log_chunk = false;
  {
    const std::lock_guard lock(g_menu.probe_mutex);
    bool known = false;
    for (std::size_t i = 0; i < g_menu.seen_state_count; ++i) {
      if (g_menu.seen_states[i] == lua_state) {
        known = true;
        state_index = i + 1;
        break;
      }
    }
    if (!known && g_menu.seen_state_count < kMaxTrackedStates) {
      g_menu.seen_states[g_menu.seen_state_count++] = lua_state;
      state_index = g_menu.seen_state_count;
      is_new_state = true;
      g_menu.probe_states.store(g_menu.seen_state_count, std::memory_order_relaxed);
    }
    if ((is_new_state || is_menu_probe_chunk(chunkname)) &&
        g_menu.probe_lines_logged < kMaxProbeLines) {
      ++g_menu.probe_lines_logged;
      should_log_chunk = true;
    }
  }
  if (!should_log_chunk) return;

  const DWORD tid = GetCurrentThreadId();
  const char* safe_chunk = chunkname != nullptr ? chunkname : "<null>";
  const char* safe_mode = mode != nullptr ? mode : "<null>";
  if (is_new_state) {
    logf(g_menu.log, "probe_menu state #%zu: L=%p tid=%lu t_ms=%llu mode=%s first_chunk=%.140s",
         state_index, lua_state, static_cast<unsigned long>(tid),
         static_cast<unsigned long long>(t_ms), safe_mode, safe_chunk);
  } else if (peek != nullptr && peek->has_first_byte) {
    logf(g_menu.log,
         "probe_menu chunk: L=%p tid=%lu t_ms=%llu rc=%d mode=%s first=0x%02x sz=%zu chunk=%.120s",
         lua_state, static_cast<unsigned long>(tid), static_cast<unsigned long long>(t_ms), rc,
         safe_mode, static_cast<unsigned>(peek->first_byte), peek->first_sz, safe_chunk);
  } else {
    logf(g_menu.log, "probe_menu chunk: L=%p tid=%lu t_ms=%llu rc=%d mode=%s chunk=%.140s",
         lua_state, static_cast<unsigned long>(tid), static_cast<unsigned long long>(t_ms), rc,
         safe_mode, safe_chunk);
  }
}

// `int lua_load(lua_State* L, lua_Reader reader, void* data, const char* chunkname,
//               const char* mode)`.
int lua_load_detour(void* lua_state, LuaReaderFn reader, void* data, const char* chunkname,
                    const char* mode) noexcept {
  if (!g_menu.active.load(std::memory_order_acquire)) {
    return g_menu.lua_load_hook.unsafe_call<int>(lua_state, reader, data, chunkname, mode);
  }
  const bool probe = g_menu.probe_mode.load(std::memory_order_relaxed);
  const bool matched = is_main_menu_chunk(chunkname);

  // Fast path: non-matching chunks outside probe mode perform zero allocations, zero locks,
  // and zero global writes.
  if (!matched && !probe) {
    return g_menu.lua_load_hook.unsafe_call<int>(lua_state, reader, data, chunkname, mode);
  }

  if (!matched) {
    // Probe M3/M4 observation of non-main-menu chunks.
    g_menu.probe_chunks.fetch_add(1, std::memory_order_relaxed);
    const int rc = g_menu.lua_load_hook.unsafe_call<int>(lua_state, reader, data, chunkname, mode);
    const DWORD last_error = GetLastError();
    record_probe_observation(lua_state, chunkname, mode, nullptr, rc);
    SetLastError(last_error);
    return rc;
  }

  // Matched `gui/menu/main_menu.tl`.
  const std::uint64_t hit = g_menu.main_menu_hits.fetch_add(1, std::memory_order_relaxed) + 1;
  if (probe) g_menu.probe_chunks.fetch_add(1, std::memory_order_relaxed);

  const MenuTileHookMode active_mode = g_menu.mode.load(std::memory_order_acquire);
  const bool mode_ok = lua_load_mode_allows_text(mode);
  std::string_view chosen_prefix;
  if (mode_ok && reader != nullptr) {
    if (active_mode == MenuTileHookMode::Inject) {
      chosen_prefix = menu_tile_prefix();
    } else if (active_mode == MenuTileHookMode::ProbeM4) {
      chosen_prefix = menu_probe_m4_prefix();
    }
  }

  // Stack-allocated wrapper state: zero heap allocation, zero locks, fully reentrant.
  // In ProbeM3 mode `chosen_prefix` is empty so menu_prefix_reader peeks first_byte without
  // altering any bytes.
  PrefixReaderState st{};
  st.orig_reader = reader;
  st.orig_data = data;
  st.prefix = chosen_prefix.empty() ? nullptr : chosen_prefix.data();
  st.prefix_len = chosen_prefix.size();

  int rc = 0;
  if (reader != nullptr) {
    rc =
        g_menu.lua_load_hook.unsafe_call<int>(lua_state, &menu_prefix_reader, &st, chunkname, mode);
  } else {
    rc = g_menu.lua_load_hook.unsafe_call<int>(lua_state, reader, data, chunkname, mode);
  }

  const char* action = "pass";
  if (!mode_ok) {
    g_menu.skipped_mode.fetch_add(1, std::memory_order_relaxed);
    action = "skipped_mode";
  } else if (st.skipped_bytecode) {
    g_menu.skipped_bytecode.fetch_add(1, std::memory_order_relaxed);
    action = "skipped_bytecode";
  } else if (st.skipped_stub) {
    g_menu.skipped_stub.fetch_add(1, std::memory_order_relaxed);
    action = "skipped_stub";
  } else if (st.injected) {
    g_menu.injected.fetch_add(1, std::memory_order_relaxed);
    action = (active_mode == MenuTileHookMode::ProbeM4) ? "injected_m4" : "injected";
  } else if (active_mode == MenuTileHookMode::ProbeM3) {
    action = "probe_m3";
  }

  const DWORD last_error = GetLastError();
  const std::uint64_t t_ms = elapsed_ms_since_arm();
  const DWORD tid = GetCurrentThreadId();
  logf(g_menu.log,
       "menu_tile lua_load: hit=#%llu L=%p tid=%lu t_ms=%llu rc=%d mode=%s first=0x%02x sz=%zu "
       "has=%d action=%s chunk=%.120s",
       static_cast<unsigned long long>(hit), lua_state, static_cast<unsigned long>(tid),
       static_cast<unsigned long long>(t_ms), rc, mode != nullptr ? mode : "<null>",
       static_cast<unsigned>(st.first_byte), st.first_sz, st.has_first_byte ? 1 : 0, action,
       chunkname != nullptr ? chunkname : "<null>");
  if (probe) {
    record_probe_observation(lua_state, chunkname, mode, &st, rc);
  }
  SetLastError(last_error);
  return rc;
}

}  // namespace

core::Result<LuaLoadTargets> activate_menu_tile_hook(std::span<std::byte> image, LogFn log,
                                                     MenuTileHookMode mode,
                                                     const char** failed_step_out) noexcept {
  try {
    const std::lock_guard lock(g_menu.lifecycle_mutex);
    if (g_menu.active.load(std::memory_order_acquire)) {
      return fail_step(log, failed_step_out, core::Errc::BadValue, "already active");
    }

    // M10 coexistence checks: refuse if a conflicting native multiplayer DLL is loaded or if
    // lua_load's entry is already patched with a jump; warn if a local winhttp.dll proxy sits
    // next to the executable.
    if (GetModuleHandleW(L"mpfever_native.dll") != nullptr) {
      return fail_step(log, failed_step_out, core::Errc::Ambiguous,
                       "conflicting module mpfever_native.dll loaded");
    }
    if (game_dir_has_file(L"winhttp.dll") && log != nullptr) {
      log("menu_tile WARNING: winhttp.dll found in game directory (possible third-party "
          "multiplayer proxy conflict)");
    }

    const char* step = "image";
    const auto targets = resolve_lua_load_targets(image, &step);
    if (!targets) return fail_step(log, failed_step_out, targets.error(), step);

    if (prologue_looks_hooked(image, targets->lua_load_rva)) {
      return fail_step(log, failed_step_out, core::Errc::Ambiguous,
                       "lua_load entry already hooked (possible mod conflict)");
    }

    auto hook = safetyhook::InlineHook::create(image.data() + targets->lua_load_rva,
                                               reinterpret_cast<void*>(&lua_load_detour),
                                               safetyhook::InlineHook::StartDisabled);
    if (!hook) {
      return fail_step(log, failed_step_out, core::Errc::BadValue, "hook could not be created");
    }

    g_menu.log = log;
    g_menu.mode.store(mode, std::memory_order_release);
    g_menu.probe_mode.store(mode != MenuTileHookMode::Inject, std::memory_order_release);
    g_menu.armed_tick_ms.store(GetTickCount64(), std::memory_order_release);
    g_menu.main_menu_hits.store(0, std::memory_order_relaxed);
    g_menu.injected.store(0, std::memory_order_relaxed);
    g_menu.skipped_bytecode.store(0, std::memory_order_relaxed);
    g_menu.skipped_stub.store(0, std::memory_order_relaxed);
    g_menu.skipped_mode.store(0, std::memory_order_relaxed);
    g_menu.probe_chunks.store(0, std::memory_order_relaxed);
    g_menu.probe_states.store(0, std::memory_order_relaxed);
    {
      const std::lock_guard plock(g_menu.probe_mutex);
      g_menu.seen_states.fill(nullptr);
      g_menu.seen_state_count = 0;
      g_menu.probe_lines_logged = 0;
    }

    g_menu.lua_load_hook = std::move(*hook);
    g_menu.active.store(true, std::memory_order_release);
    if (!g_menu.lua_load_hook.enable()) {
      g_menu.active.store(false, std::memory_order_release);
      g_menu.probe_mode.store(false, std::memory_order_release);
      g_menu.lua_load_hook = safetyhook::InlineHook{};
      g_menu.log = nullptr;
      return fail_step(log, failed_step_out, core::Errc::BadValue, "hook could not be enabled");
    }

    const char* mode_name = "inject";
    if (mode == MenuTileHookMode::ProbeM3) mode_name = "probe_m3";
    if (mode == MenuTileHookMode::ProbeM4) mode_name = "probe_m4";
    logf(log,
         "menu_tile ACTIVE (%s): lua_load=0x%x luaB_load=0x%x generic_reader=0x%x call=0x%x "
         "callers=%u tid=%lu",
         mode_name, targets->lua_load_rva, targets->lua_b_load_rva, targets->generic_reader_rva,
         targets->lua_load_call_rva, targets->callers,
         static_cast<unsigned long>(GetCurrentThreadId()));
    return *targets;
  } catch (...) {
    return fail_step(log, failed_step_out, core::Errc::BadValue, "unexpected exception");
  }
}

void deactivate_menu_tile_hook() noexcept {
  try {
    const std::lock_guard lock(g_menu.lifecycle_mutex);
    g_menu.active.store(false, std::memory_order_release);
    g_menu.probe_mode.store(false, std::memory_order_release);
    g_menu.lua_load_hook = safetyhook::InlineHook{};
    g_menu.log = nullptr;
  } catch (...) {  // NOLINT(bugprone-empty-catch): noexcept teardown
  }
}

bool menu_tile_hook_active() noexcept { return g_menu.active.load(std::memory_order_acquire); }

MenuTileStats menu_tile_stats() noexcept {
  return {
      .main_menu_hits = g_menu.main_menu_hits.load(std::memory_order_relaxed),
      .injected = g_menu.injected.load(std::memory_order_relaxed),
      .skipped_bytecode = g_menu.skipped_bytecode.load(std::memory_order_relaxed),
      .skipped_stub = g_menu.skipped_stub.load(std::memory_order_relaxed),
      .skipped_mode = g_menu.skipped_mode.load(std::memory_order_relaxed),
      .probe_chunks = g_menu.probe_chunks.load(std::memory_order_relaxed),
      .probe_states = g_menu.probe_states.load(std::memory_order_relaxed),
  };
}

}  // namespace mf3::bridge
