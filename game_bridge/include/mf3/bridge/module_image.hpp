#pragma once

// Windows only: the mapped bytes of a loaded PE module.

#include <windows.h>

#include <cstddef>
#include <span>

namespace mf3::bridge {

// `base` must be a module mapped as an image (headers at the start).
inline std::span<std::byte> module_image(void* base) noexcept {
  auto* bytes = static_cast<std::byte*>(base);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(bytes);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return {};
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(bytes + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return {};
  return {bytes, nt->OptionalHeader.SizeOfImage};
}

}  // namespace mf3::bridge
