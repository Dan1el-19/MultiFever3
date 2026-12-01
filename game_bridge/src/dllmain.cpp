// mf3_bridge.dll, proof of concept: forces a fixed Lua hash seed in the game and
// logs the commands passing through CommandList::Add (diagnostic, read only).
// Loaded by the version.dll proxy before the game's entry point runs.

#include <windows.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string_view>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/command_log.hpp"
#include "mf3/bridge/module_image.hpp"

namespace {

using Path = std::array<wchar_t, 1024>;

Path g_log_path{};
Path g_commands_path{};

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
  std::swprintf(g_commands_path.data(), g_commands_path.size(), L"%ls\\commands.log",
                directory.data());
}

void append_log(const char* line) noexcept {
  if (g_log_path.front() == L'\0') return;
  const HANDLE file = CreateFileW(g_log_path.data(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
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

// Appends a block of lines to commands.log, each prefixed like in bridge.log.
void append_commands(std::string_view block) noexcept {
  if (g_commands_path.front() == L'\0') return;
  const HANDLE file = CreateFileW(g_commands_path.data(), FILE_APPEND_DATA, FILE_SHARE_READ,
                                  nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return;
  SYSTEMTIME now{};
  GetSystemTime(&now);
  std::array<char, 64> prefix{};
  const int size =
      std::snprintf(prefix.data(), prefix.size(), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ pid=%lu ",
                    now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                    now.wMilliseconds, GetCurrentProcessId());
  while (size > 0 && !block.empty()) {
    const auto end = block.find('\n');
    const auto line = block.substr(0, end == std::string_view::npos ? block.size() : end + 1);
    DWORD written = 0;
    WriteFile(file, prefix.data(), static_cast<DWORD>(size), &written, nullptr);
    WriteFile(file, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    block.remove_prefix(line.size());
  }
  CloseHandle(file);
}

// mf3\config.txt may contain "reseed=0"; reseeding is on without it.
bool reseed_enabled() noexcept {
  std::array<wchar_t, 1024> path{};
  std::wcsncpy(path.data(), g_log_path.data(), path.size() - 1);
  wchar_t* name = std::wcsrchr(path.data(), L'\\');
  if (name == nullptr) return true;
  std::wcsncpy(name + 1, L"config.txt",
               path.size() - static_cast<std::size_t>(name + 1 - path.data()) - 1);
  const HANDLE file = CreateFileW(path.data(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return true;
  std::array<char, 1024> text{};
  DWORD size = 0;
  ReadFile(file, text.data(), static_cast<DWORD>(text.size() - 1), &size, nullptr);
  CloseHandle(file);
  return std::string_view(text.data(), size).find("reseed=0") == std::string_view::npos;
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
    // Diagnostic only: its own failure is logged and leaves makeseed hooked.
    if (mf3::bridge::activate_command_log(image, append_log, append_commands)) {
      if (mf3::bridge::activate_script_log(image, append_log) && reseed_enabled()) {
        static_cast<void>(mf3::bridge::activate_reseed(image, append_log, 0));
      }
    }
  }
  return TRUE;
}
