#pragma once

#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

// SHA-256 provider. core/ never calls an OS API; game_bridge/ implements this
// with BCrypt, tests use a fake.
class ISha256 {
 public:
  ISha256() = default;
  ISha256(const ISha256&) = delete;
  ISha256& operator=(const ISha256&) = delete;
  ISha256(ISha256&&) = delete;
  ISha256& operator=(ISha256&&) = delete;
  virtual ~ISha256() = default;

  [[nodiscard]] virtual Hash256 compute(std::span<const std::uint8_t> data) const = 0;
};

}  // namespace mf3::core
