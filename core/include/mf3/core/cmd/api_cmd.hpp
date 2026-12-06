#pragma once

// Canonical wire header for CmdKind::ApiCmd payloads produced by mod/mf3_codec
// (docs/CMD_CODEC.md) and deterministic ASCII hex conversion for C++ <-> Lua IPC.
//
// Format of ApiCmd cmd_data:
//   u8  codec_version  (must equal kApiCmdCodecVersion)
//   u16 type_id        (little-endian CmdData variant index, 0..kMaxApiCmdTypeId)
//   ... command fields encoded by mod/mf3_codec ...

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

inline constexpr std::uint8_t kApiCmdCodecVersion = 4;
inline constexpr std::uint16_t kMaxApiCmdTypeId = 62;
inline constexpr std::uint16_t kGameSetSpeedCmdTypeId = 17;
inline constexpr std::uint16_t kWorldBuildProposalCmdTypeId = 52;
inline constexpr std::size_t kApiCmdHeaderBytes = 3;

struct ApiCmdHeader {
  std::uint8_t codec_version = 0;
  std::uint16_t type_id = 0;
};

// Validates size bounds (kApiCmdHeaderBytes..kMaxCmdData), codec_version and type_id.
[[nodiscard]] Result<ApiCmdHeader> parse_api_cmd_header(
    std::span<const std::uint8_t> data) noexcept;

// Encodes a canonical GameSetSpeed (type 17) payload matching mod/mf3_codec (u8 version, u16 17,
// i64 speedup).
[[nodiscard]] Bytes encode_game_set_speed_cmd(std::int64_t speedup);

// Encodes raw bytes as lowercase ASCII hex (2 chars per byte).
[[nodiscard]] std::string hex_encode(std::span<const std::uint8_t> bytes);

// Decodes ASCII hex into bytes. Checks even length, strict hex alphabet, and checks
// `hex.size() / 2 <= max_bytes` BEFORE allocating.
[[nodiscard]] Result<Bytes> hex_decode(std::string_view hex, std::size_t max_bytes = kMaxCmdData);

}  // namespace mf3::core
