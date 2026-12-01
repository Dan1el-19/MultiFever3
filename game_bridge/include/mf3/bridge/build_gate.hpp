#pragma once

// Identity of the game build. Code that WRITES to the game uses hard coded
// layouts (docs/re_notes/command_layer_40444.md), so it runs only on a build it
// was checked against. The fingerprint is read from the PE headers of the mapped
// module (the loader does not change these fields): cheap, no hashing of the file.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace mf3::bridge {

struct BuildFingerprint {
  std::uint32_t time_date_stamp = 0;
  std::uint32_t size_of_image = 0;
  std::uint32_t checksum = 0;
  std::uint16_t sections = 0;

  friend bool operator==(const BuildFingerprint&, const BuildFingerprint&) = default;
};

// TransportFever3.exe, build 40444 (GOG), SHA-256 of the file
// FDD723F54122364E7418837290DC91E6E57ACEDAA3E3B0A8752F3F59408786AB.
inline constexpr BuildFingerprint kBuild40444{.time_date_stamp = 0x6AF70A5C,
                                              .size_of_image = 0x0437B000,
                                              .checksum = 0x042B6C61,
                                              .sections = 7};

// Empty when `image` has no PE32+ headers.
[[nodiscard]] std::optional<BuildFingerprint> read_build_fingerprint(
    std::span<const std::byte> image) noexcept;

// True when the headers of `image` carry exactly `expected`.
[[nodiscard]] bool matches_build(std::span<const std::byte> image,
                                 const BuildFingerprint& expected) noexcept;

}  // namespace mf3::bridge
