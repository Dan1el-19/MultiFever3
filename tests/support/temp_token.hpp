#pragma once

#include <cstdint>
#include <random>
#include <string>

namespace mf3::test {

// Unique per test process (random, fixed for the process lifetime). Temp paths that carry it
// do not collide when several test binaries or `ctest -j` workers run at once.
[[nodiscard]] inline const std::string& process_token() {
  static const std::string token = std::to_string(std::random_device{}());
  return token;
}

}  // namespace mf3::test
