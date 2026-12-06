#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

#include "mf3/core/cmd/api_cmd.hpp"

using mf3::core::Bytes;
using mf3::core::Errc;
using mf3::core::hex_decode;
using mf3::core::hex_encode;
using mf3::core::kApiCmdCodecVersion;
using mf3::core::kMaxApiCmdTypeId;
using mf3::core::kMaxCmdData;
using mf3::core::parse_api_cmd_header;

TEST_CASE("parse_api_cmd_header validates canonical mf3_codec header and golden vector",
          "[core][api_cmd]") {
  // Golden vector from tests/lua/test_codec.lua: EntitySetName(5, "ab", true).
  const auto decoded = hex_decode("040a000500000002000000616201");
  REQUIRE(decoded.has_value());
  CHECK(hex_encode(*decoded) == "040a000500000002000000616201");

  const auto header = parse_api_cmd_header(*decoded);
  REQUIRE(header.has_value());
  CHECK(header->codec_version == kApiCmdCodecVersion);
  CHECK(header->type_id == 10);

  // Boundary type_id = 0 and type_id = kMaxApiCmdTypeId (62).
  const Bytes min_cmd{kApiCmdCodecVersion, 0, 0};
  const auto min_h = parse_api_cmd_header(min_cmd);
  REQUIRE(min_h.has_value());
  CHECK(min_h->type_id == 0);

  const Bytes max_cmd{kApiCmdCodecVersion, static_cast<std::uint8_t>(kMaxApiCmdTypeId), 0};
  const auto max_h = parse_api_cmd_header(max_cmd);
  REQUIRE(max_h.has_value());
  CHECK(max_h->type_id == kMaxApiCmdTypeId);
}

TEST_CASE("parse_api_cmd_header rejects truncated, oversized, bad version, and unknown type_id",
          "[core][api_cmd]") {
  CHECK(parse_api_cmd_header({}).error() == Errc::Truncated);
  CHECK(parse_api_cmd_header(Bytes{kApiCmdCodecVersion, 10}).error() == Errc::Truncated);

  CHECK(parse_api_cmd_header(Bytes{0, 10, 0}).error() == Errc::BadVersion);
  CHECK(parse_api_cmd_header(Bytes{static_cast<std::uint8_t>(kApiCmdCodecVersion + 1), 10, 0})
            .error() == Errc::BadVersion);

  CHECK(parse_api_cmd_header(Bytes{kApiCmdCodecVersion, 63, 0}).error() == Errc::BadValue);
  CHECK(parse_api_cmd_header(Bytes{kApiCmdCodecVersion, 0xFF, 0x01}).error() == Errc::BadValue);

  Bytes huge(kMaxCmdData + 1U, 0);
  huge[0] = kApiCmdCodecVersion;
  huge[1] = 10;
  CHECK(parse_api_cmd_header(huge).error() == Errc::TooLarge);
}

TEST_CASE("hex_encode and hex_decode enforce even length, alphabet, and pre-allocation cap",
          "[core][api_cmd]") {
  CHECK(hex_encode({}).empty());
  const auto empty = hex_decode("");
  REQUIRE(empty.has_value());
  CHECK(empty->empty());

  const Bytes all_nibbles{0x00, 0x0F, 0x10, 0x9A, 0xBC, 0xDE, 0xFF};
  CHECK(hex_encode(all_nibbles) == "000f109abcdeff");
  // Uppercase input accepted on decode, lowercase emitted on encode.
  const auto upper = hex_decode("000F109ABCDEFF");
  REQUIRE(upper.has_value());
  CHECK(*upper == all_nibbles);

  CHECK(hex_decode("0").error() == Errc::BadValue);
  CHECK(hex_decode("01a").error() == Errc::BadValue);
  CHECK(hex_decode("zz").error() == Errc::BadValue);
  CHECK(hex_decode("0g").error() == Errc::BadValue);
  CHECK(hex_decode("01020304", 3).error() == Errc::TooLarge);
  CHECK(hex_decode("010203", 3).has_value());
}

TEST_CASE("encode_game_set_speed_cmd emits canonical GameSetSpeed (type 17) payload",
          "[core][api_cmd]") {
  // Matches codec.encode(17, { speedup = ... }) in tests/lua/test_codec.lua.
  CHECK(hex_encode(mf3::core::encode_game_set_speed_cmd(0)) == "0411000000000000000000");
  CHECK(hex_encode(mf3::core::encode_game_set_speed_cmd(1)) == "0411000100000000000000");
  CHECK(hex_encode(mf3::core::encode_game_set_speed_cmd(2)) == "0411000200000000000000");
  CHECK(hex_encode(mf3::core::encode_game_set_speed_cmd(4)) == "0411000400000000000000");

  const auto header = parse_api_cmd_header(mf3::core::encode_game_set_speed_cmd(4));
  REQUIRE(header.has_value());
  CHECK(header->codec_version == kApiCmdCodecVersion);
  CHECK(header->type_id == mf3::core::kGameSetSpeedCmdTypeId);
}
