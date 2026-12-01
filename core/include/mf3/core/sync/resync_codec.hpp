#pragma once

// Streaming zstd frame compression and decompression for v1 full-save resync.
// Isolates <zstd.h> in the .cpp implementation so mf3_core public headers
// stay free of third-party C headers.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "mf3/core/types.hpp"

namespace mf3::core {

inline constexpr int kDefaultResyncCompressionLevel = 1;
inline constexpr int kMinResyncCompressionLevel = 1;
inline constexpr int kMaxResyncCompressionLevel = 9;

struct CompressStep {
  std::size_t bytes_written = 0;
  bool finished = false;
};

class ZstdStreamCompressor {
 public:
  ZstdStreamCompressor(const ZstdStreamCompressor&) = delete;
  ZstdStreamCompressor& operator=(const ZstdStreamCompressor&) = delete;
  ZstdStreamCompressor(ZstdStreamCompressor&&) = delete;
  ZstdStreamCompressor& operator=(ZstdStreamCompressor&&) = delete;
  ~ZstdStreamCompressor();

  // Creates a compressor configured at a fast/low level with zstd content
  // checksum enabled.
  [[nodiscard]] static Result<std::unique_ptr<ZstdStreamCompressor>> create(
      int level = kDefaultResyncCompressionLevel,
      std::optional<std::uint64_t> pledged_uncompressed_bytes = std::nullopt);

  // Compresses `input` into `output`. Advances `input_consumed` by the number
  // of input bytes consumed. When `end_stream` is true and all buffered input
  // has been flushed (including frame checksum), `finished` is true.
  [[nodiscard]] Result<CompressStep> compress(std::span<const std::uint8_t> input,
                                              std::size_t& input_consumed,
                                              std::span<std::uint8_t> output, bool end_stream);

  [[nodiscard]] bool finished() const noexcept { return finished_; }

 private:
  struct Impl;
  explicit ZstdStreamCompressor(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl_;
  bool finished_ = false;
};

struct DecompressStep {
  std::size_t bytes_written = 0;
  bool frame_finished = false;
};

class ZstdStreamDecompressor {
 public:
  ZstdStreamDecompressor(const ZstdStreamDecompressor&) = delete;
  ZstdStreamDecompressor& operator=(const ZstdStreamDecompressor&) = delete;
  ZstdStreamDecompressor(ZstdStreamDecompressor&&) = delete;
  ZstdStreamDecompressor& operator=(ZstdStreamDecompressor&&) = delete;
  ~ZstdStreamDecompressor();

  // Creates a streaming zstd decoder enforcing a hard `max_uncompressed_bytes`
  // output ceiling (zip-bomb protection) and verifying the zstd frame checksum.
  [[nodiscard]] static Result<std::unique_ptr<ZstdStreamDecompressor>> create(
      std::uint64_t max_uncompressed_bytes);

  // Decompresses `input` into `output`. Advances `input_consumed` by the number
  // of input bytes consumed. Fails with TooLarge if output would exceed
  // `max_uncompressed_bytes`, TrailingBytes if extra bytes follow the zstd
  // frame, or BadValue on corrupt/invalid zstd data or checksum mismatch.
  [[nodiscard]] Result<DecompressStep> decompress(std::span<const std::uint8_t> input,
                                                  std::size_t& input_consumed,
                                                  std::span<std::uint8_t> output);

  [[nodiscard]] std::uint64_t total_output_bytes() const noexcept { return total_output_bytes_; }
  [[nodiscard]] bool frame_finished() const noexcept { return frame_finished_; }

 private:
  struct Impl;
  ZstdStreamDecompressor(std::unique_ptr<Impl> impl,
                         std::uint64_t max_uncompressed_bytes) noexcept;

  std::unique_ptr<Impl> impl_;
  std::uint64_t max_uncompressed_bytes_ = 0;
  std::uint64_t total_output_bytes_ = 0;
  bool frame_finished_ = false;
};

}  // namespace mf3::core
