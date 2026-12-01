// version.dll proxy. Loaded by the game through its dependencies, it loads
// mf3_bridge.dll and forwards every export to the real library: to
// version_chain.dll next to it when present (another proxy), else to System32.

#include <windows.h>

#include <array>
#include <cwchar>

namespace {

HINSTANCE g_self = nullptr;

using Path = std::array<wchar_t, 1024>;

bool join(Path& out, const wchar_t* directory, const wchar_t* file) noexcept {
  return std::swprintf(out.data(), out.size(), L"%ls\\%ls", directory, file) > 0;
}

// Full path of `file` in the directory this proxy was loaded from.
bool next_to_self(Path& out, const wchar_t* file) noexcept {
  Path directory{};
  const DWORD length =
      GetModuleFileNameW(g_self, directory.data(), static_cast<DWORD>(directory.size()));
  if (length == 0 || length >= directory.size()) return false;
  wchar_t* slash = std::wcsrchr(directory.data(), L'\\');
  if (slash == nullptr) return false;
  *slash = L'\0';
  return join(out, directory.data(), file);
}

bool exists(const Path& path) noexcept {
  return GetFileAttributesW(path.data()) != INVALID_FILE_ATTRIBUTES;
}

HMODULE load_target() noexcept {
  Path path{};
  if (next_to_self(path, L"version_chain.dll") && exists(path)) return LoadLibraryW(path.data());
  Path system{};
  const UINT length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
  if (length == 0 || length >= system.size() || !join(path, system.data(), L"version.dll")) {
    return nullptr;
  }
  return LoadLibraryW(path.data());
}

// Resolved on first use, never inside DllMain.
FARPROC resolve(const char* name) noexcept {
  static const HMODULE target = load_target();
  FARPROC found = target != nullptr ? GetProcAddress(target, name) : nullptr;
  if (found == nullptr) SetLastError(ERROR_PROC_NOT_FOUND);
  return found;
}

}  // namespace

#define MF3_FORWARD(result, name, parameters, arguments)                                  \
  extern "C" result WINAPI mf3_##name parameters noexcept {                               \
    static const auto real =                                                              \
        reinterpret_cast<decltype(&mf3_##name)>(reinterpret_cast<void*>(resolve(#name))); \
    return real != nullptr ? real arguments : result{};                                   \
  }

MF3_FORWARD(BOOL, GetFileVersionInfoA, (LPCSTR f, DWORD h, DWORD n, LPVOID d), (f, h, n, d))
MF3_FORWARD(BOOL, GetFileVersionInfoW, (LPCWSTR f, DWORD h, DWORD n, LPVOID d), (f, h, n, d))
MF3_FORWARD(BOOL, GetFileVersionInfoExA, (DWORD g, LPCSTR f, DWORD h, DWORD n, LPVOID d),
            (g, f, h, n, d))
MF3_FORWARD(BOOL, GetFileVersionInfoExW, (DWORD g, LPCWSTR f, DWORD h, DWORD n, LPVOID d),
            (g, f, h, n, d))
MF3_FORWARD(DWORD, GetFileVersionInfoSizeA, (LPCSTR f, LPDWORD h), (f, h))
MF3_FORWARD(DWORD, GetFileVersionInfoSizeW, (LPCWSTR f, LPDWORD h), (f, h))
MF3_FORWARD(DWORD, GetFileVersionInfoSizeExA, (DWORD g, LPCSTR f, LPDWORD h), (g, f, h))
MF3_FORWARD(DWORD, GetFileVersionInfoSizeExW, (DWORD g, LPCWSTR f, LPDWORD h), (g, f, h))
// Undocumented; four register arguments are passed through unchanged.
MF3_FORWARD(INT_PTR, GetFileVersionInfoByHandle, (void* a, void* b, void* c, void* d), (a, b, c, d))
MF3_FORWARD(DWORD, VerFindFileA,
            (DWORD g, LPCSTR a, LPCSTR b, LPCSTR c, LPSTR d, PUINT e, LPSTR f, PUINT h),
            (g, a, b, c, d, e, f, h))
MF3_FORWARD(DWORD, VerFindFileW,
            (DWORD g, LPCWSTR a, LPCWSTR b, LPCWSTR c, LPWSTR d, PUINT e, LPWSTR f, PUINT h),
            (g, a, b, c, d, e, f, h))
MF3_FORWARD(DWORD, VerInstallFileA,
            (DWORD g, LPCSTR a, LPCSTR b, LPCSTR c, LPCSTR d, LPCSTR e, LPSTR f, PUINT h),
            (g, a, b, c, d, e, f, h))
MF3_FORWARD(DWORD, VerInstallFileW,
            (DWORD g, LPCWSTR a, LPCWSTR b, LPCWSTR c, LPCWSTR d, LPCWSTR e, LPWSTR f, PUINT h),
            (g, a, b, c, d, e, f, h))
MF3_FORWARD(DWORD, VerLanguageNameA, (DWORD l, LPSTR s, DWORD n), (l, s, n))
MF3_FORWARD(DWORD, VerLanguageNameW, (DWORD l, LPWSTR s, DWORD n), (l, s, n))
MF3_FORWARD(BOOL, VerQueryValueA, (LPCVOID b, LPCSTR s, LPVOID* v, PUINT n), (b, s, v, n))
MF3_FORWARD(BOOL, VerQueryValueW, (LPCVOID b, LPCWSTR s, LPVOID* v, PUINT n), (b, s, v, n))

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID /*reserved*/) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_self = instance;
    DisableThreadLibraryCalls(instance);
    // Loaded here, under the loader lock, so hooks are in place before the
    // game's entry point creates its first Lua state. The bridge therefore does
    // nothing in DllMain that waits on threads or loads further libraries.
    Path bridge{};
    if (next_to_self(bridge, L"mf3_bridge.dll") && exists(bridge)) LoadLibraryW(bridge.data());
  }
  return TRUE;
}
