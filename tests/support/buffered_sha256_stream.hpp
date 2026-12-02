#pragma once

// Test helper: ISha256Stream that buffers everything and calls the owner's compute() once.
// For fake ISha256 implementations in tests only (production code streams in O(1) RAM).

#include <memory>
#include <span>

#include "mf3/core/hash.hpp"

namespace mf3::test {

class BufferedSha256Stream final : public mf3::core::ISha256Stream {
 public:
  explicit BufferedSha256Stream(const mf3::core::ISha256& owner) noexcept : owner_(owner) {}

  void update(std::span<const std::uint8_t> data) override {
    buf_.insert(buf_.end(), data.begin(), data.end());
  }

  [[nodiscard]] mf3::core::Hash256 finalize() override {
    const mf3::core::Hash256 digest = owner_.compute(buf_);
    buf_.clear();
    return digest;
  }

 private:
  const mf3::core::ISha256& owner_;
  mf3::core::Bytes buf_;
};

}  // namespace mf3::test
