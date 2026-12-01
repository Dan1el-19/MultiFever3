#include <catch2/catch_test_macros.hpp>

#include "mf3/core/version.hpp"

TEST_CASE("version is packed as major<<16 | minor<<8 | patch", "[version]") {
  using mf3::core::pack;
  using mf3::core::Version;

  REQUIRE(pack(Version{1, 2, 3}) == 0x010203U);
  REQUIRE(pack(Version{0, 0, 0}) == 0U);
  REQUIRE(pack(Version{255, 255, 255}) == 0xFFFFFFU);
}

TEST_CASE("current version matches the project version", "[version]") {
  const auto v = mf3::core::current_version();
  REQUIRE(v.major == 0);
  REQUIRE(v.minor == 1);
  REQUIRE(v.patch == 0);
}
