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
#include "mf3/bridge/os_hooks.hpp"
#include "mf3/bridge/resync_bridge.hpp"
#include "mf3/bridge/sync_runtime.hpp"

namespace mf3::bridge {
namespace {

// Never destroyed: the hook and the threads live as long as the process.
std::atomic<SyncRuntime*> g_runtime{nullptr};
std::atomic<LuaBridge*> g_lua_bridge{nullptr};
FlightDumper* g_dumper = nullptr;  // set before g_runtime is published
safetyhook::InlineHook* g_hook = nullptr;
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

core::Result<void> refuse(LogFn log, core::Errc error, const char* what) noexcept {
  const auto reason = core::to_string(error);
  std::array<char, 256> line{};
  std::snprintf(line.data(), line.size(), "sync DISABLED: %s (%.*s)", what,
                static_cast<int>(reason.size()), reason.data());
  log(line.data());
  return core::fail(error);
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
    if (config.sync == SyncMode::Host || config.sync == SyncMode::Join) {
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
    options.autosave = config.autosave;
    options.autosave_tag = config.autosave_tag;
    options.autosave_save_dir = active_save_dir();
    options.autosave_config.min_gap_ms =
        static_cast<mf3::sync::TimeMs>(config.autosave_interval_min) * 60'000 / 2;
    // The host's own timer carries the saves (D-104). The game's own GameSave command is dropped
    // by default and the game then stops ordering, so the timer period is one interval; with the
    // experimental release the game keeps ordering and the timer is only a safety net (1.5 x).
    options.autosave_config.release_game_command = config.autosave_release_game_save;
    options.autosave_config.own_timer_ms =
        options.autosave_config.min_gap_ms * (config.autosave_release_game_save ? 3 : 2);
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
    if (config.sync != SyncMode::Loopback && config.sync_verify) {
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
    runtime->set_flight_dumper(g_dumper);
    g_runtime.store(runtime, std::memory_order_release);
    if (!g_hook->enable()) {
      g_runtime.store(nullptr, std::memory_order_release);
      return refuse(log, core::Errc::BadValue, "hook could not be enabled");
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
