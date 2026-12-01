// mf3_bridge.dll, proof of concept: forces a fixed Lua hash seed in the game.
// Loaded by the version.dll proxy before the game's entry point runs.

#include <windows.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <cwchar>

#include "mf3/bridge/activate.hpp"
#include "mf3/bridge/module_image.hpp"

namespace {

using Path = std::array<wchar_t, 1024>;

Path g_log_path{};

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

bool host_is_game() noexcept {
  Path path{};
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) return false;
  const wchar_t* name = std::wcsrchr(path.data(), L'\\');
  return name != nullptr && _wcsicmp(name + 1, L"TransportFever3.exe") == 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID /*reserved*/) {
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
  static_cast<void>(mf3::bridge::activate(mf3::bridge::module_image(GetModuleHandleW(nullptr)),
                                          mf3::bridge::kPocSeed, append_log));
  return TRUE;
}
