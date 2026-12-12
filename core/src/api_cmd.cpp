#include "mf3/core/cmd/api_cmd.hpp"

#include <array>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {
namespace {

constexpr std::array<char, 16> kHexDigits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                             '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};

int hex_nibble(char ch) noexcept {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  if (ch >= 'A' && ch <= 'F') {
    return 10 + (ch - 'A');
  }
  return -1;
}

}  // namespace

Result<ApiCmdHeader> parse_api_cmd_header(std::span<const std::uint8_t> data) noexcept {
  if (data.size() < kApiCmdHeaderBytes) {
    return fail(Errc::Truncated);
  }
  if (data.size() > kMaxCmdData) {
    return fail(Errc::TooLarge);
  }
  ByteReader reader(data);
  const std::uint8_t version = reader.u8();
  const std::uint16_t type_id = reader.u16();
  if (!reader.ok()) {
    return fail(Errc::Truncated);
  }
  if (version != kApiCmdCodecVersion) {
    return fail(Errc::BadVersion);
  }
  if (type_id > kMaxApiCmdTypeId) {
    return fail(Errc::BadValue);
  }
  return ApiCmdHeader{.codec_version = version, .type_id = type_id};
}

Bytes encode_game_set_speed_cmd(std::int64_t speedup) {
  Bytes out;
  out.reserve(kApiCmdHeaderBytes + 8U);
  ByteWriter writer(out);
  writer.u8(kApiCmdCodecVersion);
  writer.u16(kGameSetSpeedCmdTypeId);
  writer.u64(static_cast<std::uint64_t>(speedup));
  return out;
}

std::string hex_encode(std::span<const std::uint8_t> bytes) {
  std::string out;
  out.resize(bytes.size() * 2U);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const std::uint8_t b = bytes[i];
    out[i * 2U] = kHexDigits[(b >> 4U) & 0x0FU];
    out[i * 2U + 1U] = kHexDigits[b & 0x0FU];
  }
  return out;
}

Result<Bytes> hex_decode(std::string_view hex, std::size_t max_bytes) {
  if ((hex.size() & 1U) != 0U) {
    return fail(Errc::BadValue);
  }
  const std::size_t out_len = hex.size() / 2U;
  if (out_len > max_bytes) {
    return fail(Errc::TooLarge);
  }
  Bytes out;
  out.resize(out_len);
  for (std::size_t i = 0; i < out_len; ++i) {
    const int hi = hex_nibble(hex[i * 2U]);
    const int lo = hex_nibble(hex[i * 2U + 1U]);
    if (hi < 0 || lo < 0) {
      return fail(Errc::BadValue);
    }
    out[i] =
        static_cast<std::uint8_t>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo));
  }
  return out;
}

}  // namespace mf3::core
