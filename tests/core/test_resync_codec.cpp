#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "mf3/core/sync/resync_codec.hpp"
#include "mf3/core/types.hpp"

using namespace mf3::core;

namespace {

Bytes make_test_payload(std::size_t size) {
  Bytes out(size);
  std::uint32_t x = 0x12345678U;
  for (std::size_t i = 0; i < size; ++i) {
    if ((i & 31U) < 16U) {
      out[i] = static_cast<std::uint8_t>(i & 0x0FU);
    } else {
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      out[i] = static_cast<std::uint8_t>(x & 0xFFU);
    }
  }
  return out;
}

Bytes compress_all(std::span<const std::uint8_t> input, std::size_t in_chunk, std::size_t out_chunk,
                   int level = kDefaultResyncCompressionLevel) {
  auto comp_res = ZstdStreamCompressor::create(level, input.size());
  REQUIRE(comp_res.has_value());
  auto comp = std::move(*comp_res);

  Bytes compressed;
  Bytes out_buf(out_chunk);
  std::size_t pos = 0;
  while (!comp->finished()) {
    const std::size_t rem = input.size() - pos;
    const std::size_t take = std::min(rem, in_chunk);
    const bool end_stream = (pos + take == input.size());
    std::size_t consumed = 0;
    const auto step = comp->compress(input.subspan(pos, take), consumed, out_buf, end_stream);
    REQUIRE(step.has_value());
    pos += consumed;
    compressed.insert(compressed.end(), out_buf.begin(),
                      out_buf.begin() + static_cast<std::ptrdiff_t>(step->bytes_written));
  }
  REQUIRE(pos == input.size());
  return compressed;
}

}  // namespace

TEST_CASE("ZstdStreamCompressor and ZstdStreamDecompressor round-trip across sizes",
          "[core][resync_codec]") {
  for (const std::size_t size :
       {std::size_t{0}, std::size_t{1}, std::size_t{1024}, std::size_t{512} * 1024}) {
    const Bytes original = make_test_payload(size);
    const Bytes compressed = compress_all(original, 777, 1024);
    REQUIRE_FALSE(compressed.empty());

    auto dec_res = ZstdStreamDecompressor::create(size);
    REQUIRE(dec_res.has_value());
    auto dec = std::move(*dec_res);

    Bytes restored;
    Bytes out_buf(513);
    std::size_t pos = 0;
    while (pos < compressed.size()) {
      const std::size_t take = std::min<std::size_t>(compressed.size() - pos, 333);
      std::size_t in_off = 0;
      while (in_off < take || !dec->frame_finished()) {
        std::size_t consumed = 0;
        const auto step = dec->decompress(
            std::span<const std::uint8_t>(compressed).subspan(pos + in_off, take - in_off),
            consumed, out_buf);
        REQUIRE(step.has_value());
        in_off += consumed;
        restored.insert(restored.end(), out_buf.begin(),
                        out_buf.begin() + static_cast<std::ptrdiff_t>(step->bytes_written));
        if (step->frame_finished || (in_off >= take && step->bytes_written == 0)) {
          break;
        }
      }
      pos += take;
    }

    REQUIRE(dec->frame_finished());
    REQUIRE(dec->total_output_bytes() == size);
    REQUIRE(restored == original);
  }
}

TEST_CASE("ZstdStreamDecompressor rejects corruption, zip-bombs, trailing bytes and truncation",
          "[core][resync_codec]") {
  const Bytes original = make_test_payload(64 * 1024);
  const Bytes compressed = compress_all(original, 8192, 8192);

  SECTION("corrupted byte is caught by zstd checksum or decoder") {
    Bytes bad = compressed;
    bad[bad.size() / 2] ^= 0x5AU;
    auto dec = *ZstdStreamDecompressor::create(original.size());
    Bytes out_buf(8192);
    bool saw_error = false;
    std::size_t pos = 0;
    while (pos < bad.size()) {
      std::size_t consumed = 0;
      const auto step =
          dec->decompress(std::span<const std::uint8_t>(bad).subspan(pos), consumed, out_buf);
      if (!step) {
        REQUIRE(step.error() == Errc::BadValue);
        saw_error = true;
        break;
      }
      pos += consumed;
      if (step->frame_finished) {
        break;
      }
    }
    REQUIRE(saw_error);
  }

  SECTION("zip-bomb exceeding max_uncompressed_bytes returns TooLarge") {
    const Bytes zeros(128 * 1024, 0x00);
    const Bytes comp_zeros = compress_all(zeros, 32768, 32768);

    auto dec = *ZstdStreamDecompressor::create(4096);
    Bytes out_buf(1024);
    std::size_t pos = 0;
    bool saw_too_large = false;
    while (pos < comp_zeros.size() || !dec->frame_finished()) {
      std::size_t consumed = 0;
      const auto step = dec->decompress(std::span<const std::uint8_t>(comp_zeros).subspan(pos),
                                        consumed, out_buf);
      if (!step) {
        REQUIRE(step.error() == Errc::TooLarge);
        saw_too_large = true;
        break;
      }
      pos += consumed;
      if (pos >= comp_zeros.size() && step->bytes_written == 0) {
        break;
      }
    }
    REQUIRE(saw_too_large);
  }

  SECTION("trailing bytes or second zstd frame returns TrailingBytes") {
    Bytes with_trailing = compressed;
    with_trailing.insert(with_trailing.end(), compressed.begin(), compressed.end());

    auto dec = *ZstdStreamDecompressor::create(original.size() * 2);
    Bytes out_buf(16384);
    std::size_t pos = 0;
    bool saw_trailing = false;
    while (pos < with_trailing.size()) {
      std::size_t consumed = 0;
      const auto step = dec->decompress(std::span<const std::uint8_t>(with_trailing).subspan(pos),
                                        consumed, out_buf);
      if (!step) {
        REQUIRE(step.error() == Errc::TrailingBytes);
        saw_trailing = true;
        break;
      }
      pos += consumed;
    }
    REQUIRE(saw_trailing);
  }

  SECTION("truncated stream does not report frame_finished") {
    const Bytes truncated(compressed.begin(), compressed.end() - 4);
    auto dec = *ZstdStreamDecompressor::create(original.size());
    Bytes out_buf(16384);
    std::size_t pos = 0;
    while (pos < truncated.size()) {
      std::size_t consumed = 0;
      const auto step =
          dec->decompress(std::span<const std::uint8_t>(truncated).subspan(pos), consumed, out_buf);
      REQUIRE(step.has_value());
      pos += consumed;
      if (pos >= truncated.size() && step->bytes_written == 0) {
        break;
      }
    }
    REQUIRE_FALSE(dec->frame_finished());
  }
}
