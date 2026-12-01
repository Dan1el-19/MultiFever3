#pragma once

// Portable FIPS 180-4 SHA-256 implementation for tests (no OS crypto deps).
// Supports O(1)-RAM streaming via ISha256Stream as well as one-shot compute().

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "mf3/core/hash.hpp"
#include "mf3/core/types.hpp"

namespace mf3::test {

class PortableSha256Stream final : public mf3::core::ISha256Stream {
 public:
  PortableSha256Stream() noexcept = default;

  void update(std::span<const std::uint8_t> data) override {
    if (finalized_ || data.empty()) {
      return;
    }
    total_bits_ += static_cast<std::uint64_t>(data.size()) * 8ULL;

    std::size_t pos = 0;
    if (buf_len_ > 0) {
      const std::size_t take = std::min(data.size(), 64U - buf_len_);
      std::copy_n(data.data(), take, block_.data() + buf_len_);
      buf_len_ += take;
      pos += take;
      if (buf_len_ == 64) {
        compress(block_.data());
        buf_len_ = 0;
      }
    }

    while (data.size() - pos >= 64) {
      compress(data.data() + pos);
      pos += 64;
    }

    if (pos < data.size()) {
      const std::size_t rem = data.size() - pos;
      std::copy_n(data.data() + pos, rem, block_.data());
      buf_len_ = rem;
    }
  }

  [[nodiscard]] mf3::core::Hash256 finalize() override {
    if (!finalized_) {
      finalized_ = true;
      block_[buf_len_++] = 0x80U;
      if (buf_len_ > 56) {
        std::fill(block_.begin() + static_cast<std::ptrdiff_t>(buf_len_), block_.end(),
                  std::uint8_t{0});
        compress(block_.data());
        buf_len_ = 0;
      }
      std::fill(block_.begin() + static_cast<std::ptrdiff_t>(buf_len_), block_.begin() + 56,
                std::uint8_t{0});
      for (int i = 0; i < 8; ++i) {
        block_[56 + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(total_bits_ >> (56 - 8 * i));
      }
      compress(block_.data());
    }

    mf3::core::Hash256 out{};
    for (std::size_t i = 0; i < 8; ++i) {
      const std::uint32_t w = state_[i];
      out[4 * i + 0] = static_cast<std::uint8_t>(w >> 24);
      out[4 * i + 1] = static_cast<std::uint8_t>(w >> 16);
      out[4 * i + 2] = static_cast<std::uint8_t>(w >> 8);
      out[4 * i + 3] = static_cast<std::uint8_t>(w);
    }
    return out;
  }

 private:
  void compress(const std::uint8_t* block) noexcept {
    static constexpr std::array<std::uint32_t, 64> kRound = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U,
        0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU,
        0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU,
        0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
        0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
        0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U,
        0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U,
        0xc67178f2U,
    };

    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
      const std::size_t j = i * 4;
      w[i] = (static_cast<std::uint32_t>(block[j]) << 24) |
             (static_cast<std::uint32_t>(block[j + 1]) << 16) |
             (static_cast<std::uint32_t>(block[j + 2]) << 8) |
             static_cast<std::uint32_t>(block[j + 3]);
    }
    for (std::size_t i = 16; i < 64; ++i) {
      const std::uint32_t s0 =
          std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 =
          std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (std::size_t i = 0; i < 64; ++i) {
      const std::uint32_t s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
      const std::uint32_t ch = (e & f) ^ ((~e) & g);
      const std::uint32_t temp1 = h + s1 + ch + kRound[i] + w[i];
      const std::uint32_t s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
  }

  std::array<std::uint32_t, 8> state_ = {
      0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
      0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
  };
  std::array<std::uint8_t, 64> block_{};
  std::size_t buf_len_ = 0;
  std::uint64_t total_bits_ = 0;
  bool finalized_ = false;
};

class PortableSha256 final : public mf3::core::ISha256 {
 public:
  [[nodiscard]] mf3::core::Hash256 compute(std::span<const std::uint8_t> data) const override {
    PortableSha256Stream stream;
    stream.update(data);
    return stream.finalize();
  }

  [[nodiscard]] std::unique_ptr<mf3::core::ISha256Stream> create_stream() const override {
    return std::make_unique<PortableSha256Stream>();
  }
};

}  // namespace mf3::test
