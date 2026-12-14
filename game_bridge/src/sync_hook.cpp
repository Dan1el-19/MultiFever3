#include "mf3/bridge/sync_hook.hpp"

#include <windows.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <optional>
#include <safetyhook.hpp>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "mf3/bridge/bcrypt_sha256.hpp"
#include "mf3/bridge/build_gate.hpp"
#include "mf3/bridge/command_log.hpp"
#include "mf3/bridge/determinism.hpp"
#include "mf3/bridge/flight_dump.hpp"
#include "mf3/bridge/handshake_hashes.hpp"
#include "mf3/bridge/lua_ipc.hpp"
#include "mf3/bridge/menu_lobby_service.hpp"
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/resync_bridge.hpp"
#include "mf3/bridge/sync_runtime.hpp"
#include "mf3/core/net/handshake.hpp"

namespace mf3::bridge {
namespace {

// Never destroyed: the hook and the threads live as long as the process.
std::atomic<SyncRuntime*> g_runtime{nullptr};
std::atomic<LuaBridge*> g_lua_bridge{nullptr};
FlightDumper* g_dumper = nullptr;  // set before g_runtime is published
safetyhook::InlineHook* g_hook = nullptr;
safetyhook::InlineHook* g_autosave_hook = nullptr;  // game_autosave_hook=1 (D-160)
LogFn g_log = nullptr;
HMODULE g_module = nullptr;
std::atomic<DWORD> g_ui_thread{0};
std::atomic<DWORD> g_first_add_thread{0};
std::atomic<bool> g_wake_pending{false};
bool g_warned_thread = false;  // UI thread only

// ReadProcessMemory / WriteProcessMemory fail on unmapped or protected pages instead of
// faulting.
bool read_memory(std::uint64_t address, void* out, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), out, size,
                           &done) != FALSE &&
         done == size;
}

bool write_memory(std::uint64_t address, const void* data, std::size_t size) noexcept {
  SIZE_T done = 0;
  return address != 0 &&
         WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), data, size,
                            &done) != FALSE &&
         done == size;
}

std::uint32_t current_thread() noexcept { return GetCurrentThreadId(); }

// %APPDATA%\Transport Fever 3\mf3\<name>: written to a temporary file next to it and moved
// over the target, so a reader (or a kill in the middle) never sees half a file.
class WinFileSink final : public IFileSink {
 public:
  bool configured() const noexcept { return directory_.front() != L'\0'; }

  void configure() noexcept {
    std::array<wchar_t, 512> appdata{};
    const DWORD length =
        GetEnvironmentVariableW(L"APPDATA", appdata.data(), static_cast<DWORD>(appdata.size()));
    if (length == 0 || length >= appdata.size()) return;
    std::swprintf(directory_.data(), directory_.size(), L"%ls\\Transport Fever 3\\mf3",
                  appdata.data());
    CreateDirectoryW(directory_.data(), nullptr);
  }

  bool replace(std::string_view name, std::span<const std::uint8_t> data) noexcept override {
    if (!configured() || name.empty() || name.size() > 64) return false;
    std::array<wchar_t, 80> wide{};
    for (std::size_t i = 0; i < name.size(); ++i) wide[i] = static_cast<wchar_t>(name[i]);
    std::array<wchar_t, 1024> target{};
    std::array<wchar_t, 1024> temporary{};
    std::swprintf(target.data(), target.size(), L"%ls\\%ls", directory_.data(), wide.data());
    std::swprintf(temporary.data(), temporary.size(), L"%ls.tmp", target.data());
    const HANDLE file = CreateFileW(temporary.data(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    std::size_t done = 0;
    while (ok && done < data.size()) {
      const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - done, 1U << 20U));
      DWORD written = 0;
      ok = WriteFile(file, data.data() + done, chunk, &written, nullptr) != FALSE && written > 0;
      done += written;
    }
    ok = ok && FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    ok = ok && MoveFileExW(temporary.data(), target.data(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(temporary.data());
    return ok;
  }

 private:
  std::array<wchar_t, 512> directory_{};
};

class WinEnv final : public ISyncEnv {
 public:
  std::optional<std::int64_t> update_count() noexcept override { return published_update_count(); }
  WorldSnapshot world_snapshot() noexcept override {
    const PublishedWorldState state = published_world_state();
    return WorldSnapshot{
        .update_count = state.update_count,
        .tick_count = state.tick_count,
        .world_entity = state.world_entity,
        .update_calls = state.update_calls,
        .has_update_calls = state.available,
        .has_world_lifecycle = state.has_world_lifecycle,
        .world_active = state.world_active,
        .world_generation = state.world_generation,
        .world_stop_count = state.world_stop_count,
    };
  }
  void log(std::string_view line) noexcept override {
    try {
      const std::string text(line);
      g_log(text.c_str());
    } catch (...) {  // NOLINT(bugprone-empty-catch): a log line is never worth a crash
    }
  }
  void world_nonce(std::uint64_t nonce) noexcept override {
    static_cast<void>(set_reseed_world_nonce(nonce));  // false when the reseeding is off
  }
};

// The trampoline of the detour: the real CommandList::Add.
class WinOriginal final : public IAddOriginal {
 public:
  void* call(void* list, void* result, void* command, void* callback,
             void* progress) noexcept override {
    return g_hook->unsafe_call<void*>(list, result, command, callback, progress);
  }
};

std::uint64_t return_address() noexcept {
#if defined(_MSC_VER)
  return reinterpret_cast<std::uint64_t>(_ReturnAddress());
#else
  return reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
#endif
}

// CommandList::Add(this, result, Command, std::function, weak_ptr<CmdProgress>), MSVC x64.
// Suppress: the arguments were moved into the deferral store (or refused and reported); the
// result is an empty handle, which all 45 callers only destroy (sync_spike_40444.md §3.2).
void* add_detour(void* list, void* result, void* command, void* callback, void* progress) noexcept {
  SyncRuntime* runtime = g_runtime.load(std::memory_order_acquire);
  if (runtime != nullptr) {
    const DWORD last_error = GetLastError();
    DWORD expected = 0;
    g_first_add_thread.compare_exchange_strong(expected, GetCurrentThreadId());
    const AddCall call{.list = reinterpret_cast<std::uint64_t>(list),
                       .command = reinterpret_cast<std::uint64_t>(command),
                       .callback = reinterpret_cast<std::uint64_t>(callback),
                       .progress = reinterpret_cast<std::uint64_t>(progress),
                       .return_address = return_address()};
    const bool suppress = runtime->on_add(call) == mf3::sync::Verdict::Suppress;
    SetLastError(last_error);
    if (suppress) {
      if (result != nullptr) *static_cast<void**>(result) = nullptr;
      return result;
    }
  }
  return g_hook->unsafe_call<void*>(list, result, command, callback, progress);
}

// UI::CGameUI::AutoSave(this), MSVC x64, void (docs/re_notes/game_autosave_40444.md, D-160).
// Called from UI::CGameUI::DoStep on the UI thread, which zeroes the game's autosave timer right
// after the call, so returning without the original re-arms nothing and loops nowhere [STAT].
// Returning first means the game never shows its dialog, never sets its saving flag and never
// sends its GameSave command; the request goes to the autosave controller instead.
void auto_save_detour(void* game_ui) noexcept {
  SyncRuntime* runtime = g_runtime.load(std::memory_order_acquire);
  if (runtime != nullptr) {
    const DWORD last_error = GetLastError();
    const bool taken = runtime->gate().take_game_autosave();
    SetLastError(last_error);
    if (taken) return;
  }
  g_autosave_hook->unsafe_call<void>(game_ui);
}

// Another inline hook already sits at the entry: a jump where the function's prologue belongs.
bool entry_looks_hooked(std::span<const std::byte> image, std::uint32_t rva) noexcept {
  if (rva + 2U > image.size()) return false;
  const auto b0 = std::to_integer<std::uint8_t>(image[rva]);
  const auto b1 = std::to_integer<std::uint8_t>(image[rva + 1U]);
  return b0 == 0xE9U || (b0 == 0xFFU && b1 == 0x25U);
}

// The window of the game: the largest visible top level window of this process without an
// owner. Its thread is the UI thread (the spike saw every Add there).
struct Largest {
  HWND window = nullptr;
  long area = 0;
};

BOOL CALLBACK consider_window(HWND window, LPARAM param) {
  auto& best = *reinterpret_cast<Largest*>(param);
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  if (pid != GetCurrentProcessId() || IsWindowVisible(window) == FALSE ||
      GetWindow(window, GW_OWNER) != nullptr) {
    return TRUE;
  }
  RECT rect{};
  if (GetWindowRect(window, &rect) == FALSE) return TRUE;
  const long area = (rect.right - rect.left) * (rect.bottom - rect.top);
  if (area > best.area) best = {.window = window, .area = area};
  return TRUE;
}

DWORD find_ui_thread() noexcept {
  Largest best;
  EnumWindows(consider_window, reinterpret_cast<LPARAM>(&best));
  return best.window == nullptr ? 0 : GetWindowThreadProcessId(best.window, nullptr);
}

// Runs on the UI thread, inside the message retrieval of the game's own loop.
LRESULT CALLBACK get_message_proc(int code, WPARAM wparam, LPARAM lparam) {
  if (code >= 0) {
    g_wake_pending.store(false);
    SyncRuntime* runtime = g_runtime.load(std::memory_order_acquire);
    // The game is closing: write the black box here, in the normal context of the UI
    // thread, not in DllMain (loader lock, other modules may be gone). Whether the game
    // sends WM_QUIT / WM_CLOSE through its message loop is not checked in the game; the
    // periodic dump is the safety net.
    if (runtime != nullptr && lparam != 0) {
      const UINT message = reinterpret_cast<const MSG*>(lparam)->message;
      if (message == WM_QUIT || message == WM_CLOSE) runtime->dump_flight_now("game closing");
    }
    if (runtime != nullptr) {
      const DWORD last_error = GetLastError();
      runtime->pump(GetTickCount64());
      const DWORD first = g_first_add_thread.load();
      if (!g_warned_thread && first != 0 && first != g_ui_thread.load()) {
        g_warned_thread = true;
        g_log("sync WARNING: the first Add came from a thread other than the window thread");
      }
      SetLastError(last_error);
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// Finds the UI thread, hooks its message loop, then wakes it every few milliseconds (a
// posted thread message makes the game's PeekMessage / GetMessage return, so the hook
// runs even when the player does nothing). The wake is coalesced: one pending at a time.
DWORD WINAPI ticker(LPVOID) {
  DWORD ui = 0;
  while (ui == 0) {
    Sleep(250);
    ui = find_ui_thread();
  }
  g_ui_thread.store(ui);
  SyncRuntime* runtime = g_runtime.load(std::memory_order_acquire);
  runtime->set_ui_thread(ui);
  const HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, get_message_proc, g_module, ui);
  if (hook == nullptr) {
    std::array<char, 96> line{};
    std::snprintf(line.data(), line.size(), "sync DISABLED at run time: SetWindowsHookEx error %lu",
                  GetLastError());
    g_log(line.data());
    runtime->stop("could not hook the UI thread");  // not on the UI thread: nothing pending yet
    return 0;
  }
  std::array<char, 96> line{};
  std::snprintf(line.data(), line.size(), "sync: UI thread %lu hooked", ui);
  g_log(line.data());
  for (;;) {
    Sleep(10);
    if (!g_wake_pending.exchange(true)) {
      if (PostThreadMessageW(ui, WM_NULL, 0, 0) == FALSE) g_wake_pending.store(false);
    }
  }
}

std::filesystem::path path_from_utf8(const std::string& text) {
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                       static_cast<int>(text.size()), nullptr, 0);
  if (size <= 0) return {};
  std::wstring wide(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                      wide.data(), size);
  return std::filesystem::path(wide);
}

// <game>\ (the folder of TransportFever3.exe) and %APPDATA%\Transport Fever 3.
ModRoots mod_roots() {
  ModRoots roots;
  std::array<wchar_t, 1024> exe{};
  const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
  if (length != 0 && length < exe.size()) {
    roots.game_dir = std::filesystem::path(exe.data()).parent_path();
  }
  std::array<wchar_t, 512> appdata{};
  const DWORD n =
      GetEnvironmentVariableW(L"APPDATA", appdata.data(), static_cast<DWORD>(appdata.size()));
  if (n != 0 && n < appdata.size()) {
    roots.user_dir = std::filesystem::path(appdata.data()) / L"Transport Fever 3";
  }
  return roots;
}

// The folder in an environment variable, empty when the variable is unset.
std::filesystem::path env_dir(const wchar_t* name) {
  std::array<wchar_t, 1024> value{};
  const DWORD n = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
  if (n == 0 || n >= value.size()) return {};
  return std::filesystem::path(value.data());
}

core::Result<void> refuse(LogFn log, core::Errc error, const char* what) noexcept {
  const auto reason = core::to_string(error);
  std::array<char, 256> line{};
  std::snprintf(line.data(), line.size(), "sync DISABLED: %s (%.*s)", what,
                static_cast<int>(reason.size()), reason.data());
  log(line.data());
  return core::fail(error);
}

// sync=menu (D-127): the `lobby.*` routes of the main-menu tile on the os.getenv IPC channel and
// the lobby that creates the session in the menu. Never destroyed, like the runtime: the pump
// thread and the index worker live as long as the process.
core::Result<MenuLobbyService*> start_menu_lobby(std::span<std::byte> image, LogFn log,
                                                 const BridgeConfig& config,
                                                 const SyncOptions& options) {
  static BcryptSha256 menu_sha;  // never destroyed: the worker threads may outlive everything
  if (!menu_sha.available()) {
    static_cast<void>(
        refuse(log, core::Errc::NotFound, "BCrypt SHA-256 unavailable for the menu lobby"));
    return core::fail(core::Errc::NotFound);
  }
  // In the lobby phase the handshake compares the game build and the hook set only; the mods
  // and the save are compared by the manifest and the lobby (docs/MOD_SYNC.md §9).
  HandshakeHashes hashes;
  if (config.sync_verify) {
    note_active_hook("sync_add");
    if (config.sync_intercept) note_active_hook("sync_intercept");
    const auto ids = active_hook_ids();
    const auto digest = core::hook_set_hash(menu_sha, options.game_build, options.mf3_version, ids);
    if (!digest) {
      static_cast<void>(refuse(log, digest.error(), "hook digest for the menu lobby"));
      return core::fail(digest.error());
    }
    hashes.hook_set = *digest;
  } else {
    log("sync WARNING: sync_verify=0, the lobby handshake does not check the hooks");
  }
  const auto sites = activate_os_getenv_ipc(image, log);
  if (!sites) {
    static_cast<void>(refuse(log, sites.error(), "os.getenv IPC for the menu lobby"));
    return core::fail(sites.error());
  }

  MenuLobbyService::Options mo;
  mo.sha = &menu_sha;
  mo.hasher = &menu_sha;
  mo.roots = mod_roots();
  // <Public>\mod.io\10640\mods ([STAT] docs/research/mod_sync.md §8); no guessed drive.
  mo.modhub_dir = modhub_mods_dir(env_dir(L"PUBLIC"));
  if (mo.modhub_dir.empty()) {
    log("sync WARNING: no %PUBLIC%, Mod Hub packages are not found by the menu lobby");
  }
  mo.save_dir = options.autosave_save_dir;  // the resync bridge's folder when it is active
  if (mo.save_dir.empty()) {
    const auto appdata = env_dir(L"APPDATA");
    if (!appdata.empty()) mo.save_dir = appdata / L"Transport Fever 3" / L"save";
  }
  mo.host_config = session_host_config(options, hashes);
  mo.client_config = session_client_config(options, hashes);
  mo.save_provider = options.save_provider;
  mo.resync_sha256 = options.save_provider != nullptr ? options.resync_sha256 : nullptr;
  mo.transport = make_tcp_lobby_transport();
  // The routes are registered once the sync hook is enabled (activate_sync): no lobby without it.
  return new MenuLobbyService(std::move(mo));  // NOLINT: never destroyed
}

}  // namespace

core::Result<void> activate_lua_bridge(std::span<std::byte> image, LogFn log,
                                       const BuildFingerprint& expected_build,
                                       const LuaBridgeConfig& bridge_config) noexcept {
  try {
    if (g_lua_bridge.load(std::memory_order_acquire) != nullptr) {
      return {};
    }
    const auto sites = activate_os_getenv_ipc(image, log, expected_build);
    if (!sites) {
      return core::fail(sites.error());
    }
    auto bridge = std::make_unique<LuaBridge>(bridge_config);
    LuaBridge* raw = bridge.get();
    register_os_getenv_ipc_route("cmd.", [raw](std::string_view body, std::uint32_t thread_id) {
      return raw->handle_ipc(body, thread_id);
    });
    g_lua_bridge.store(bridge.release(), std::memory_order_release);
    std::array<char, 160> line{};
    std::snprintf(line.data(), line.size(),
                  "lua bridge ACTIVE: os.getenv IPC sites=%u stage_match=%s ttl_ms=%llu",
                  sites->count,
                  bridge_config.stage_match == StageMatch::Latest ? "latest" : "thread",
                  static_cast<unsigned long long>(bridge_config.stage_ttl_ms));
    log(line.data());
    return {};
  } catch (...) {
    unregister_os_getenv_ipc_route("cmd.");
    deactivate_os_getenv_ipc();
    return refuse(log, core::Errc::BadValue, "lua bridge unexpected exception");
  }
}

void deactivate_lua_bridge() noexcept {
  unregister_os_getenv_ipc_route("cmd.");
  deactivate_os_getenv_ipc();
  LuaBridge* bridge = g_lua_bridge.exchange(nullptr, std::memory_order_acq_rel);
  delete bridge;
}

LuaBridge* active_lua_bridge() noexcept { return g_lua_bridge.load(std::memory_order_acquire); }

core::Result<void> activate_sync(std::span<std::byte> image, LogFn log,
                                 const BridgeConfig& config) noexcept {
  try {
    if (g_runtime.load() != nullptr) return refuse(log, core::Errc::BadValue, "already active");
    if (config.sync == SyncMode::Off) return refuse(log, core::Errc::BadValue, "mode is off");
    if (config.sync == SyncMode::Host || config.sync == SyncMode::Join ||
        config.sync == SyncMode::Menu) {
      if (const auto blocked = host_join_block_reason()) {
        const std::string msg = "Host/Join blocked (fail-closed): " + *blocked;
        return refuse(log, core::Errc::BadValue, msg.c_str());
      }
    }
    // The sizes of Command and std::function and the layout of the control block are hard
    // coded: run only on the build they were read from.
    if (!matches_build(image, kBuild40444)) {
      return refuse(log, core::Errc::BadValue, "game build is not the one the layouts are from");
    }
    // The counter machinery must be up (published by the simulation thread).
    if (!published_update_count_available()) {
      return refuse(log, core::Errc::NotFound, "GameTime counter is not published");
    }
    const char* step = "image";
    const auto targets =
        resolve_command_list_add(image, reinterpret_cast<std::uint64_t>(image.data()), &step);
    if (!targets) return refuse(log, targets.error(), step);
    // UI::CGameUI::AutoSave (D-160): fail-closed, no session without it when it is asked for.
    std::optional<GameAutosaveTargets> autosave_targets;
    if (config.game_autosave_hook && !config.autosave) {
      log("sync WARNING: game_autosave_hook=1 needs autosave=1; the game's autosave is not hooked");
    } else if (config.game_autosave_hook) {
      const char* autosave_step = "image";
      const auto found = resolve_game_autosave_targets(
          image, reinterpret_cast<std::uint64_t>(image.data()), targets->add_rva, &autosave_step);
      if (!found) {
        const std::string msg = std::string("game_autosave_hook: ") + autosave_step;
        return refuse(log, found.error(), msg.c_str());
      }
      if (entry_looks_hooked(image, found->auto_save_rva)) {
        return refuse(log, core::Errc::Ambiguous, "game_autosave_hook: entry already hooked");
      }
      autosave_targets = *found;
      note_active_hook("game_autosave");
    }

    g_log = log;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&get_message_proc), &g_module) == FALSE) {
      return refuse(log, core::Errc::BadValue, "module handle");
    }

    static WinEnv env;
    static WinOriginal original;
    SyncOptions options;
    options.mode = config.sync;
    options.address = config.sync_address;
    options.port = config.sync_port;
    options.intercept = config.sync_intercept;
    options.steps_per_tick_1x = config.sync_steps_per_tick;
    options.input_delay_ticks = config.sync_input_delay;
    if (config.lua_bridge) {
      options.lua_bridge = active_lua_bridge();
    }
    options.unpause_to_start = config.unpause_to_start;
    options.autosave = config.autosave;
    options.cmd_timing = config.cmd_timing;
    options.autosave_tag = config.autosave_tag;
    options.autosave_save_dir = active_save_dir();
    options.autosave_config.min_gap_ms =
        static_cast<mf3::sync::TimeMs>(config.autosave_interval_min) * 60'000 / 2;
    // The host's own timer carries the saves (D-104). The game's own GameSave command is dropped
    // by default and the game then stops ordering, so the timer period is one interval; with the
    // experimental release the game keeps ordering and the timer is only a safety net (1.5 x).
    options.autosave_config.release_game_command = config.autosave_release_game_save;
    // With the AutoSave hook (D-160) the game keeps asking once per interval, so the timer is a
    // safety net as in the release mode.
    options.game_autosave_hooked = autosave_targets.has_value();
    options.autosave_config.own_timer_ms =
        options.autosave_config.min_gap_ms *
        (config.autosave_release_game_save || options.game_autosave_hooked ? 3 : 2);
    if (config.resync_provider) {
      options.save_provider = active_save_provider();
      options.resync_sha256 = active_resync_sha256();
      options.save_bridge_channel = active_save_bridge_channel();
      options.manual_resync_cooldown_ms = 5000;
      options.allow_force_desync = config.resync_debug;
    }
    // Digests of the handshake (hooks, mods, save), on a worker thread: reading the mod
    // folders must not stall the UI thread. Needs BCrypt SHA-256; without it no session
    // (fail-closed). sync_verify=0 skips all of it (zeros on both sides, tests only).
    MenuLobbyService* menu_service = nullptr;
    if (config.sync == SyncMode::Menu) {
      const auto service = start_menu_lobby(image, log, config, options);
      if (!service) return core::fail(service.error());
      menu_service = *service;
      options.menu_sessions = menu_service;
    } else if (config.sync != SyncMode::Loopback && config.sync_verify) {
      static BcryptSha256 hash_sha;  // never destroyed: the worker may outlive everything
      if (!hash_sha.available()) {
        return refuse(log, core::Errc::NotFound, "BCrypt SHA-256 unavailable for the handshake");
      }
      note_active_hook("sync_add");
      if (config.sync_intercept) note_active_hook("sync_intercept");
      HandshakeInputs inputs;
      inputs.game_build = options.game_build;
      inputs.mf3_version = options.mf3_version;
      inputs.hook_ids = active_hook_ids();
      inputs.roots = mod_roots();
      inputs.mods = parse_mod_selection(config.sync_mods);
      inputs.save_path = path_from_utf8(config.sync_save);
      static AsyncHandshakeHashes* source = nullptr;
      if (source == nullptr) {
        source = new AsyncHandshakeHashes(std::move(inputs), hash_sha, hash_sha);  // NOLINT
      }
      options.hash_source = source;
    } else if (config.sync != SyncMode::Loopback) {
      log("sync WARNING: sync_verify=0, the handshake does not check hooks, mods or save");
    }
    // The black box goes to disk when the session ends and when the game closes
    // (flight_<pid>.mf3l, read by tools/mf3_logdiff); never destroyed, like the runtime.
    static WinFileSink sink;
    sink.configure();
    if (sink.configured()) {
      g_dumper = new FlightDumper(sink, GetCurrentProcessId(),  // NOLINT: never destroyed
                                  [](const std::string& line) { g_log(line.c_str()); });
    } else {
      log("sync WARNING: no %APPDATA%, the black box will not be written to disk");
    }
    // Created in pass-through (the gate intercepts only once the session runs).
    auto* runtime = new SyncRuntime(std::move(options), env, original, read_memory, write_memory,
                                    current_thread);  // NOLINT: never destroyed
    auto hook = safetyhook::InlineHook::create(image.data() + targets->add_rva,
                                               reinterpret_cast<void*>(&add_detour),
                                               safetyhook::InlineHook::StartDisabled);
    if (!hook) return refuse(log, core::Errc::BadValue, "hook could not be created");
    // The trampoline must be published before the first detour call.
    g_hook = new safetyhook::InlineHook(std::move(*hook));
    if (autosave_targets) {
      auto autosave_hook = safetyhook::InlineHook::create(
          image.data() + autosave_targets->auto_save_rva,
          reinterpret_cast<void*>(&auto_save_detour), safetyhook::InlineHook::StartDisabled);
      if (!autosave_hook) {
        return refuse(log, core::Errc::BadValue, "game_autosave_hook: hook could not be created");
      }
      g_autosave_hook = new safetyhook::InlineHook(std::move(*autosave_hook));
    }
    runtime->set_flight_dumper(g_dumper);
    g_runtime.store(runtime, std::memory_order_release);
    if (!g_hook->enable()) {
      g_runtime.store(nullptr, std::memory_order_release);
      return refuse(log, core::Errc::BadValue, "hook could not be enabled");
    }
    if (g_autosave_hook != nullptr && !g_autosave_hook->enable()) {
      g_runtime.store(nullptr, std::memory_order_release);
      static_cast<void>(g_hook->disable());
      return refuse(log, core::Errc::BadValue, "game_autosave_hook: hook could not be enabled");
    }
    if (autosave_targets) {
      std::array<char, 192> autosave_line{};
      std::snprintf(autosave_line.data(), autosave_line.size(),
                    "game_autosave_hook ACTIVE: UI::CGameUI::AutoSave rva=0x%x AutoSave2 rva=0x%x "
                    "call site rva=0x%x (D-160)",
                    autosave_targets->auto_save_rva, autosave_targets->auto_save2_rva,
                    autosave_targets->call_site_rva);
      log(autosave_line.data());
    }
    if (menu_service != nullptr) {
      register_os_getenv_ipc_route("lobby.", [menu_service](std::string_view body, std::uint32_t) {
        return menu_service->handle(body);
      });
    }
    const HANDLE thread = CreateThread(nullptr, 0, ticker, nullptr, 0, nullptr);
    if (thread == nullptr) {
      // The detour stays installed and passes everything through; only the pump is missing.
      log("sync WARNING: ticker thread could not be started; the session will not run");
    } else {
      CloseHandle(thread);
    }
    std::array<char, 256> line{};
    std::snprintf(line.data(), line.size(),
                  "sync ACTIVE: mode=%s CommandList::Add rva=0x%x lua_bridge=%d resync=%d "
                  "(EXPERIMENTAL, game stepping not controlled)",
                  config.sync == SyncMode::Loopback ? "loopback"
                  : config.sync == SyncMode::Host   ? "host"
                  : config.sync == SyncMode::Menu   ? "menu"
                                                    : "join",
                  targets->add_rva, active_lua_bridge() != nullptr ? 1 : 0,
                  active_save_provider() != nullptr ? 1 : 0);
    log(line.data());
    return {};
  } catch (...) {
    return refuse(log, core::Errc::BadValue, "unexpected exception");
  }
}

}  // namespace mf3::bridge
