#include "mf3/bridge/build_gate.hpp"

#include <cstring>

namespace mf3::bridge {
namespace {

template <class T>
std::optional<T> load(std::span<const std::byte> bytes, std::uint64_t at) noexcept {
  if (at > bytes.size() || bytes.size() - at < sizeof(T)) return std::nullopt;
  T value{};
  std::memcpy(&value, bytes.data() + at, sizeof value);  // x64: little endian like the PE format
  return value;
}

}  // namespace

std::optional<BuildFingerprint> read_build_fingerprint(std::span<const std::byte> image) noexcept {
  constexpr std::uint16_t kDosMagic = 0x5A4D;
  constexpr std::uint32_t kPeMagic = 0x00004550;
  constexpr std::uint16_t kPe32Plus = 0x20B;
  const auto dos = load<std::uint16_t>(image, 0);
  const auto pe = load<std::uint32_t>(image, 0x3C);
  if (!dos || *dos != kDosMagic || !pe) return std::nullopt;
  const auto signature = load<std::uint32_t>(image, *pe);
  const std::uint64_t optional = std::uint64_t{*pe} + 24;
  const auto magic = load<std::uint16_t>(image, optional);
  const auto sections = load<std::uint16_t>(image, std::uint64_t{*pe} + 6);
  const auto stamp = load<std::uint32_t>(image, std::uint64_t{*pe} + 8);
  const auto size = load<std::uint32_t>(image, optional + 56);
  const auto checksum = load<std::uint32_t>(image, optional + 64);
  if (!signature || *signature != kPeMagic || !magic || *magic != kPe32Plus || !sections ||
      !stamp || !size || !checksum) {
    return std::nullopt;
  }
  return BuildFingerprint{.time_date_stamp = *stamp,
                          .size_of_image = *size,
                          .checksum = *checksum,
                          .sections = *sections};
}

bool matches_build(std::span<const std::byte> image, const BuildFingerprint& expected) noexcept {
  const auto found = read_build_fingerprint(image);
  return found && *found == expected;
}

}  // namespace mf3::bridge
