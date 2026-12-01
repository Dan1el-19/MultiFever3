#pragma once

#include <memory>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

// Incremental SHA-256 stream. Avoids buffering large payloads (such as 50+ MB
// saves) in memory when backed by BCrypt or a portable streaming hasher.
class ISha256Stream {
 public:
  ISha256Stream() = default;
  ISha256Stream(const ISha256Stream&) = delete;
  ISha256Stream& operator=(const ISha256Stream&) = delete;
  ISha256Stream(ISha256Stream&&) = delete;
  ISha256Stream& operator=(ISha256Stream&&) = delete;
  virtual ~ISha256Stream() = default;

  virtual void update(std::span<const std::uint8_t> data) = 0;
  [[nodiscard]] virtual Hash256 finalize() = 0;
};

// SHA-256 provider. core/ never calls an OS API; game_bridge/ implements this
// with BCrypt, tests use a portable SHA-256 or fake.
class ISha256 {
 public:
  ISha256() = default;
  ISha256(const ISha256&) = delete;
  ISha256& operator=(const ISha256&) = delete;
  ISha256(ISha256&&) = delete;
  ISha256& operator=(ISha256&&) = delete;
  virtual ~ISha256() = default;

  [[nodiscard]] virtual Hash256 compute(std::span<const std::uint8_t> data) const = 0;

  // Default implementation buffers into Bytes and delegates to compute().
  // Production implementations (BCrypt, PortableSha256) override this for O(1) RAM.
  [[nodiscard]] virtual std::unique_ptr<ISha256Stream> create_stream() const;
};

}  // namespace mf3::core
