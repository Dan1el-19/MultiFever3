#include "mf3/core/sync/resync_codec.hpp"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace mf3::core {

struct ZstdStreamCompressor::Impl {
  ZSTD_CCtx* cctx = nullptr;

  Impl() = default;
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;
  ~Impl() {
    if (cctx != nullptr) {
      ZSTD_freeCCtx(cctx);
    }
  }
};

ZstdStreamCompressor::ZstdStreamCompressor(std::unique_ptr<Impl> impl) noexcept
    : impl_(std::move(impl)) {}

ZstdStreamCompressor::~ZstdStreamCompressor() = default;

Result<std::unique_ptr<ZstdStreamCompressor>> ZstdStreamCompressor::create(
    int level, std::optional<std::uint64_t> pledged_uncompressed_bytes) {
  auto impl = std::make_unique<Impl>();
  impl->cctx = ZSTD_createCCtx();
  if (impl->cctx == nullptr) {
    return fail(Errc::BadValue);
  }

  const int clamped = std::clamp(level, kMinResyncCompressionLevel, kMaxResyncCompressionLevel);
  if (ZSTD_isError(ZSTD_CCtx_setParameter(impl->cctx, ZSTD_c_compressionLevel, clamped)) != 0) {
    return fail(Errc::BadValue);
  }
  if (ZSTD_isError(ZSTD_CCtx_setParameter(impl->cctx, ZSTD_c_checksumFlag, 1)) != 0) {
    return fail(Errc::BadValue);
  }
  if (pledged_uncompressed_bytes.has_value()) {
    const auto pledged = static_cast<unsigned long long>(*pledged_uncompressed_bytes);
    if (ZSTD_isError(ZSTD_CCtx_setPledgedSrcSize(impl->cctx, pledged)) != 0) {
      return fail(Errc::BadValue);
    }
  }

  return std::unique_ptr<ZstdStreamCompressor>(new ZstdStreamCompressor(std::move(impl)));
}

Result<CompressStep> ZstdStreamCompressor::compress(std::span<const std::uint8_t> input,
                                                    std::size_t& input_consumed,
                                                    std::span<std::uint8_t> output,
                                                    bool end_stream) {
  input_consumed = 0;
  if (finished_) {
    return fail(Errc::OutOfOrder);
  }
  if (output.empty()) {
    return fail(Errc::BadValue);
  }

  ZSTD_inBuffer in_buf{input.data(), input.size(), 0};
  ZSTD_outBuffer out_buf{output.data(), output.size(), 0};
  const ZSTD_EndDirective mode = end_stream ? ZSTD_e_end : ZSTD_e_continue;

  const std::size_t ret = ZSTD_compressStream2(impl_->cctx, &out_buf, &in_buf, mode);
  if (ZSTD_isError(ret) != 0) {
    return fail(Errc::BadValue);
  }

  input_consumed = in_buf.pos;
  finished_ = end_stream && (ret == 0);
  return CompressStep{.bytes_written = out_buf.pos, .finished = finished_};
}

struct ZstdStreamDecompressor::Impl {
  ZSTD_DCtx* dctx = nullptr;

  Impl() = default;
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;
  ~Impl() {
    if (dctx != nullptr) {
      ZSTD_freeDCtx(dctx);
    }
  }
};

ZstdStreamDecompressor::ZstdStreamDecompressor(std::unique_ptr<Impl> impl,
                                               std::uint64_t max_uncompressed_bytes) noexcept
    : impl_(std::move(impl)), max_uncompressed_bytes_(max_uncompressed_bytes) {}

ZstdStreamDecompressor::~ZstdStreamDecompressor() = default;

Result<std::unique_ptr<ZstdStreamDecompressor>> ZstdStreamDecompressor::create(
    std::uint64_t max_uncompressed_bytes) {
  auto impl = std::make_unique<Impl>();
  impl->dctx = ZSTD_createDCtx();
  if (impl->dctx == nullptr) {
    return fail(Errc::BadValue);
  }
  return std::unique_ptr<ZstdStreamDecompressor>(
      new ZstdStreamDecompressor(std::move(impl), max_uncompressed_bytes));
}

Result<DecompressStep> ZstdStreamDecompressor::decompress(std::span<const std::uint8_t> input,
                                                          std::size_t& input_consumed,
                                                          std::span<std::uint8_t> output) {
  input_consumed = 0;
  if (frame_finished_) {
    if (!input.empty()) {
      return fail(Errc::TrailingBytes);
    }
    return DecompressStep{.bytes_written = 0, .frame_finished = true};
  }
  if (output.empty()) {
    return fail(Errc::BadValue);
  }

  const std::uint64_t remaining_cap = max_uncompressed_bytes_ - total_output_bytes_;
  std::array<std::uint8_t, 1> overflow_probe{};
  const bool probe_mode = (remaining_cap == 0);

  std::size_t allowed_out = 0;
  if (probe_mode) {
    allowed_out = overflow_probe.size();
  } else {
    const std::uint64_t max_size_t = std::numeric_limits<std::size_t>::max();
    allowed_out = std::min<std::size_t>(
        output.size(),
        static_cast<std::size_t>(std::min<std::uint64_t>(remaining_cap, max_size_t)));
  }

  ZSTD_inBuffer in_buf{input.data(), input.size(), 0};
  ZSTD_outBuffer out_buf{probe_mode ? overflow_probe.data() : output.data(), allowed_out, 0};

  const std::size_t ret = ZSTD_decompressStream(impl_->dctx, &out_buf, &in_buf);
  if (ZSTD_isError(ret) != 0) {
    return fail(Errc::BadValue);
  }

  input_consumed = in_buf.pos;
  if (probe_mode) {
    if (out_buf.pos > 0) {
      return fail(Errc::TooLarge);
    }
    if (ret == 0) {
      frame_finished_ = true;
      if (in_buf.pos < in_buf.size) {
        return fail(Errc::TrailingBytes);
      }
    }
    return DecompressStep{.bytes_written = 0, .frame_finished = frame_finished_};
  }

  total_output_bytes_ += out_buf.pos;
  if (ret == 0) {
    frame_finished_ = true;
    if (in_buf.pos < in_buf.size) {
      return fail(Errc::TrailingBytes);
    }
  }

  return DecompressStep{.bytes_written = out_buf.pos, .frame_finished = frame_finished_};
}

}  // namespace mf3::core
