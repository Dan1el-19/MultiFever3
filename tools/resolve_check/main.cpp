// Developer tool: runs the resolver on a game executable without starting it.
// Usage: mf3_resolve_check <path to TransportFever3.exe>

#include <windows.h>

#include <chrono>
#include <cstdio>

#include "mf3/bridge/module_image.hpp"
#include "mf3/bridge/symbol_resolver.hpp"

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) {
    std::puts("usage: mf3_resolve_check <exe>");
    return 2;
  }
  // Mapped like the loader maps it (offset == RVA), but never executed.
  const HMODULE mapped =
      LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_AS_DATAFILE);
  if (mapped == nullptr) {
    std::printf("cannot map the file, error %lu\n", GetLastError());
    return 2;
  }
  auto* base = reinterpret_cast<void*>(reinterpret_cast<ULONG_PTR>(mapped) & ~ULONG_PTR{3});

  const auto begin = std::chrono::steady_clock::now();
  const auto found = mf3::bridge::resolve_makeseed(mf3::bridge::module_image(base));
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - begin)
                      .count();
  if (!found) {
    const auto reason = mf3::core::to_string(found.error());
    std::printf("makeseed: %.*s (%lld ms)\n", static_cast<int>(reason.size()), reason.data(),
                static_cast<long long>(ms));
    return 1;
  }
  std::printf("makeseed rva=0x%x lua_newstate rva=0x%x (%lld ms)\n", found->makeseed_rva,
              found->lua_newstate_rva, static_cast<long long>(ms));
  return 0;
}
