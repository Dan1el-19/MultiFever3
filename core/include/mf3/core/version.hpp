#pragma once

#include <cstdint>
#include <string_view>

namespace mf3::core {

struct Version {
  std::uint8_t major;
  std::uint8_t minor;
  std::uint8_t patch;
};

// Version of the mf3 build. Packed into HELLO_REQ.mf3_version (docs/PROTOCOL.md).
[[nodiscard]] Version current_version() noexcept;

// Packs a version as `major << 16 | minor << 8 | patch`.
[[nodiscard]] constexpr std::uint32_t pack(Version v) noexcept {
  return (static_cast<std::uint32_t>(v.major) << 16) | (static_cast<std::uint32_t>(v.minor) << 8) |
         static_cast<std::uint32_t>(v.patch);
}

}  // namespace mf3::core
