// Loads the built proxy from a scratch directory, next to optional test doubles.
#include <windows.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr std::array kExports = {"GetFileVersionInfoA",
                                 "GetFileVersionInfoByHandle",
                                 "GetFileVersionInfoExA",
                                 "GetFileVersionInfoExW",
                                 "GetFileVersionInfoSizeA",
                                 "GetFileVersionInfoSizeExA",
                                 "GetFileVersionInfoSizeExW",
                                 "GetFileVersionInfoSizeW",
                                 "GetFileVersionInfoW",
                                 "VerFindFileA",
                                 "VerFindFileW",
                                 "VerInstallFileA",
                                 "VerInstallFileW",
                                 "VerLanguageNameA",
                                 "VerLanguageNameW",
                                 "VerQueryValueA",
                                 "VerQueryValueW"};

using SizeW = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
using InfoW = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
using QueryW = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

template <class Fn>
Fn symbol(HMODULE module, const char* name) {
  return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(module, name)));
}

fs::path system_file(const wchar_t* name) {
  std::array<wchar_t, MAX_PATH> dir{};
  GetSystemDirectoryW(dir.data(), MAX_PATH);
  return fs::path(dir.data()) / name;
}

// A fresh directory per case; the loaded DLLs stay locked until process exit.
fs::path stage(const std::string& name) {
  const fs::path dir = fs::temp_directory_path() /
                       ("mf3_proxy_" + std::to_string(GetCurrentProcessId()) + "_" + name);
  fs::create_directories(dir);
  fs::copy_file(MF3_PROXY_DLL, dir / "version.dll", fs::copy_options::overwrite_existing);
  return dir;
}

}  // namespace

TEST_CASE("the proxy exports the whole version.dll interface", "[proxy]") {
  const HMODULE proxy = LoadLibraryW((stage("exports") / "version.dll").c_str());
  REQUIRE(proxy != nullptr);
  for (const char* name : kExports) {
    INFO(name);
    REQUIRE(GetProcAddress(proxy, name) != nullptr);
  }
}

TEST_CASE("calls are forwarded to the system version.dll", "[proxy]") {
  const HMODULE proxy = LoadLibraryW((stage("system") / "version.dll").c_str());
  REQUIRE(proxy != nullptr);
  const fs::path target = system_file(L"kernel32.dll");

  DWORD unused = 0;
  const DWORD size = symbol<SizeW>(proxy, "GetFileVersionInfoSizeW")(target.c_str(), &unused);
  REQUIRE(size > 0);
  std::vector<std::uint8_t> data(size);
  REQUIRE(symbol<InfoW>(proxy, "GetFileVersionInfoW")(target.c_str(), 0, size, data.data()));
  void* value = nullptr;
  UINT length = 0;
  REQUIRE(symbol<QueryW>(proxy, "VerQueryValueW")(data.data(), L"\\", &value, &length));
  REQUIRE(static_cast<const VS_FIXEDFILEINFO*>(value)->dwSignature == 0xFEEF04BD);
}

TEST_CASE("version_chain.dll next to the proxy takes the calls", "[proxy]") {
  const fs::path dir = stage("chain");
  fs::copy_file(MF3_FAKE_CHAIN_DLL, dir / "version_chain.dll",
                fs::copy_options::overwrite_existing);
  const HMODULE proxy = LoadLibraryW((dir / "version.dll").c_str());
  REQUIRE(proxy != nullptr);

  DWORD unused = 0;
  REQUIRE(symbol<SizeW>(proxy, "GetFileVersionInfoSizeW")(L"anything", &unused) == 4242);
  // An export the chained DLL lacks fails cleanly.
  REQUIRE(symbol<InfoW>(proxy, "GetFileVersionInfoW")(L"anything", 0, 0, nullptr) == FALSE);
  REQUIRE(GetLastError() == ERROR_PROC_NOT_FOUND);
}

TEST_CASE("mf3_bridge.dll next to the proxy is loaded with it", "[proxy]") {
  const fs::path dir = stage("bridge");
  fs::copy_file(MF3_FAKE_BRIDGE_DLL, dir / "mf3_bridge.dll", fs::copy_options::overwrite_existing);
  SetEnvironmentVariableW(L"MF3_FAKE_BRIDGE", nullptr);

  REQUIRE(LoadLibraryW((dir / "version.dll").c_str()) != nullptr);

  std::array<wchar_t, 16> value{};
  REQUIRE(GetEnvironmentVariableW(L"MF3_FAKE_BRIDGE", value.data(), 16) > 0);
  REQUIRE(std::wstring(value.data()) == L"loaded");
}
