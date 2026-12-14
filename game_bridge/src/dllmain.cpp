// mf3_bridge.dll, proof of concept: forces a fixed Lua hash seed in the game. The
// diagnostics (command and script logs) and the reseeding experiment are off
// unless mf3\config.txt switches them on.
// Loaded by the version.dll proxy before the game's entry point runs.

#include <windows.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string_view>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/command_log.hpp"
#include "mf3/bridge/config.hpp"
#include "mf3/bridge/handshake_hashes.hpp"
#include "mf3/bridge/module_image.hpp"
#include "mf3/bridge/rotating_log.hpp"

namespace {

using Path = std::array<wchar_t, 1024>;

// commands_<pid>.log (also the script and reseed lines) stays below about 8 MiB, plus
// the previous generation in commands_<pid>.log.1. One file per process: two game instances
// share the folder, and a file opened for writing without FILE_SHARE_WRITE (the rotation
// also needs one owner) made the second instance silently write nothing (D-52).
constexpr std::uint64_t kCommandsLogLimit = std::uint64_t{8} << 20U;

Path g_log_path{};
Path g_config_path{};
mf3::bridge::RotatingLog g_commands_log;

// %APPDATA%\Transport Fever 3\mf3\bridge.log (the game's user data folder).
void open_log() noexcept {
  Path appdata{};
  const DWORD length =
      GetEnvironmentVariableW(L"APPDATA", appdata.data(), static_cast<DWORD>(appdata.size()));
  if (length == 0 || length >= appdata.size()) return;
  Path directory{};
  std::swprintf(directory.data(), directory.size(), L"%ls\\Transport Fever 3\\mf3", appdata.data());
  CreateDirectoryW(directory.data(), nullptr);
  std::swprintf(g_log_path.data(), g_log_path.size(), L"%ls\\bridge.log", directory.data());
  std::swprintf(g_config_path.data(), g_config_path.size(), L"%ls\\config.txt", directory.data());
  // MF3_CONFIG=<full path of a file> in the environment of one process replaces config.txt
  // for that process: two game instances share %APPDATA% but need different `sync` modes.
  Path override_path{};
  const DWORD override_length = GetEnvironmentVariableW(L"MF3_CONFIG", override_path.data(),
                                                        static_cast<DWORD>(override_path.size()));
  if (override_length != 0 && override_length < override_path.size()) {
    g_config_path = override_path;
  }
  std::array<wchar_t, 1024> commands_path{};
  std::swprintf(commands_path.data(), commands_path.size(), L"%ls\\commands_%lu.log",
                directory.data(), static_cast<unsigned long>(GetCurrentProcessId()));
  g_commands_log.configure(commands_path.data(), kCommandsLogLimit);
}

void append_log(const char* line) noexcept {
  if (g_log_path.front() == L'\0') return;
  const HANDLE file =
      CreateFileW(g_log_path.data(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  SYSTEMTIME now{};
  GetSystemTime(&now);
  std::array<char, 320> text{};
  const int size =
      std::snprintf(text.data(), text.size(), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ pid=%lu %s\r\n",
                    now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                    now.wMilliseconds, GetCurrentProcessId(), line);
  if (size > 0) {
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(std::strlen(text.data())), &written, nullptr);
  }
  CloseHandle(file);
}

// Appends a block of lines to commands_<pid>.log, each prefixed like in bridge.log.
void append_commands(std::string_view block) noexcept {
  SYSTEMTIME now{};
  GetSystemTime(&now);
  std::array<char, 64> prefix{};
  const int size =
      std::snprintf(prefix.data(), prefix.size(), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ pid=%lu ",
                    now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                    now.wMilliseconds, GetCurrentProcessId());
  if (size > 0) {
    g_commands_log.append(std::string_view(prefix.data(), static_cast<std::size_t>(size)), block);
  }
}

// mf3\config.txt (config.hpp). Everything is off when the file is missing,
// unreadable or too long.
mf3::bridge::BridgeConfig read_config() noexcept {
  if (g_config_path.front() == L'\0') return {};
  const HANDLE file =
      CreateFileW(g_config_path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return {};
  std::array<char, mf3::bridge::kMaxConfigBytes + 1> text{};
  DWORD size = 0;
  const BOOL read = ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &size, nullptr);
  CloseHandle(file);
  if (read == FALSE || size > mf3::bridge::kMaxConfigBytes) return {};
  return mf3::bridge::parse_config(std::string_view(text.data(), size));
}

bool host_is_game() noexcept {
  Path path{};
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) return false;
  const wchar_t* name = std::wcsrchr(path.data(), L'\\');
  return name != nullptr && _wcsicmp(name + 1, L"TransportFever3.exe") == 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
  // A non-null `reserved` on detach means the process is exiting.
  if (reason == DLL_PROCESS_DETACH && reserved != nullptr) {
    mf3::bridge::dump_command_counts_at_exit();
  }
  if (reason != DLL_PROCESS_ATTACH) return TRUE;
  DisableThreadLibraryCalls(instance);
  if (!host_is_game()) return TRUE;
  // The hooks stay installed for the whole process: pin the module.
  HMODULE pinned = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                     reinterpret_cast<LPCWSTR>(&append_log), &pinned);
  open_log();
  append_log("mf3_bridge loaded");
  // A failure leaves the game untouched; the reason is in the log.
  const auto image = mf3::bridge::module_image(GetModuleHandleW(nullptr));
  if (mf3::bridge::activate(image, mf3::bridge::kPocSeed, append_log)) {
    mf3::bridge::note_active_hook("makeseed");
    // The diagnostics and the experiments are off unless the config asks for them.
    const auto config = read_config();
    std::array<char, 448> line{};
    std::snprintf(
        line.data(), line.size(),
        "config: log_commands=%d log_scripts=%d reseed=%d sync=%d lua_bridge=%d "
        "resync_provider=%d resync_debug=%d probe_alloc=%d probe_gametime=%d "
        "det_script_pool=%d det_sim_step=%d det_free_id_sort=%d det_getlocaltime=%d "
        "det_tick_step=%d tick_step_max_per_batch=%u menu_tile=%d probe_menu=%d stage_match=%d "
        "stage_ttl_ms=%u",
        config.log_commands ? 1 : 0, config.log_scripts ? 1 : 0, config.reseed ? 1 : 0,
        static_cast<int>(config.sync), config.lua_bridge ? 1 : 0, config.resync_provider ? 1 : 0,
        config.resync_debug ? 1 : 0, config.probe_alloc ? 1 : 0, config.probe_gametime ? 1 : 0,
        config.det_script_pool ? 1 : 0, config.det_sim_step ? 1 : 0,
        config.det_free_id_sort ? 1 : 0, config.det_getlocaltime ? 1 : 0,
        config.det_tick_step ? 1 : 0, static_cast<unsigned>(config.tick_step_max_per_batch),
        config.menu_tile ? 1 : 0, config.probe_menu ? 1 : 0, static_cast<int>(config.stage_match),
        config.stage_ttl_ms);
    append_log(line.data());
    mf3::bridge::activate_extras(image, append_log, append_commands, config);
  }
  return TRUE;
}
