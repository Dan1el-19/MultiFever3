#include <catch2/catch_test_macros.hpp>

#include "mf3/core/types.hpp"

TEST_CASE("runtime target errors have readable names", "[types]") {
  using mf3::core::Errc;

  REQUIRE(mf3::core::to_string(Errc::NotFound) == "not found");
  REQUIRE(mf3::core::to_string(Errc::Ambiguous) == "ambiguous");
}
