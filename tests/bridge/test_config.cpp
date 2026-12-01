#include <catch2/catch_test_macros.hpp>
#include <string>

#include "mf3/bridge/config.hpp"

using mf3::bridge::BridgeConfig;
using mf3::bridge::parse_config;

TEST_CASE("everything is off without a config", "[config]") {
  const BridgeConfig config = parse_config("");

  CHECK_FALSE(config.log_commands);
  CHECK_FALSE(config.log_scripts);
  CHECK_FALSE(config.reseed);
  CHECK_FALSE(config.any());
}

TEST_CASE("a switch is on only with the value 1", "[config]") {
  const BridgeConfig config = parse_config("reseed=1\nlog_commands=1\nlog_scripts=1\n");

  CHECK(config.reseed);
  CHECK(config.log_commands);
  CHECK(config.log_scripts);
  CHECK(config.any());

  for (const char* text : {"reseed=0", "reseed=", "reseed=2", "reseed=01", "reseed=true",
                           "reseed=1 # on", "reseed = yes", "reseed"}) {
    CAPTURE(text);
    CHECK_FALSE(parse_config(text).reseed);
  }
}

TEST_CASE("the switches are independent", "[config]") {
  const BridgeConfig config = parse_config("log_scripts=1");

  CHECK(config.log_scripts);
  CHECK_FALSE(config.log_commands);
  CHECK_FALSE(config.reseed);
}

TEST_CASE("whitespace, line ends and comments", "[config]") {
  const BridgeConfig config =
      parse_config("# reseed=1\r\n; log_scripts=1\r\n  log_commands = 1 \t\r\nreseed=1");

  CHECK(config.log_commands);
  CHECK(config.reseed);
  CHECK_FALSE(config.log_scripts);
}

TEST_CASE("unknown keys and lookalikes change nothing", "[config]") {
  const BridgeConfig config = parse_config("xreseed=1\nreseed2=1\nRESEED=1\nlog=1\n=1\n");

  CHECK_FALSE(config.any());
}

TEST_CASE("for a repeated key the last line counts", "[config]") {
  CHECK_FALSE(parse_config("reseed=1\nreseed=0").reseed);
  CHECK(parse_config("reseed=0\nreseed=1").reseed);
}

TEST_CASE("a file over the limit is not read", "[config]") {
  std::string text(mf3::bridge::kMaxConfigBytes - 11, '#');
  text += "\nreseed=1\n";
  REQUIRE(text.size() <= mf3::bridge::kMaxConfigBytes);
  CHECK(parse_config(text).reseed);

  text += std::string(mf3::bridge::kMaxConfigBytes, '#');
  CHECK_FALSE(parse_config(text).any());
}
