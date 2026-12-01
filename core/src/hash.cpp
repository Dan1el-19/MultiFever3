#include "mf3/core/hash.hpp"

#include <memory>

namespace mf3::core {
namespace {

class BufferedSha256Stream final : public ISha256Stream {
 public:
  explicit BufferedSha256Stream(const ISha256& owner) noexcept : owner_(owner) {}

  void update(std::span<const std::uint8_t> data) override {
    buf_.insert(buf_.end(), data.begin(), data.end());
  }

  [[nodiscard]] Hash256 finalize() override {
    const Hash256 digest = owner_.compute(buf_);
    buf_.clear();
    return digest;
  }

 private:
  const ISha256& owner_;
  Bytes buf_;
};

}  // namespace

std::unique_ptr<ISha256Stream> ISha256::create_stream() const {
  return std::make_unique<BufferedSha256Stream>(*this);
}

}  // namespace mf3::core
