#include "lobby_save_transfer.hpp"

#include <algorithm>
#include <span>
#include <utility>

namespace mf3::net::detail {
namespace {

using mf3::core::Errc;
using mf3::core::LobbySaveError;

constexpr std::size_t kReadBufBytes = std::size_t{64} * 1024;
constexpr std::size_t kDecompressBufBytes = std::size_t{256} * 1024;

}  // namespace

// ---- LobbySaveSender -------------------------------------------------------

mf3::core::Result<std::unique_ptr<LobbySaveSender>> LobbySaveSender::create(
    mf3::core::LobbySaveSourceFile file, const mf3::core::Hash256& save_sha256,
    const mf3::core::ISha256* sha256, const LobbySaveLimits& limits) {
  if (file.reader == nullptr || limits.chunk_bytes == 0 ||
      limits.chunk_bytes > mf3::core::kMaxResyncChunk) {
    return mf3::core::fail(Errc::BadValue);
  }
  if (file.uncompressed_bytes > limits.max_save_bytes) {
    return mf3::core::fail(Errc::TooLarge);
  }
  auto compressor =
      mf3::core::ZstdStreamCompressor::create(limits.compression_level, file.uncompressed_bytes);
  if (!compressor) {
    return mf3::core::fail(compressor.error());
  }
  std::unique_ptr<LobbySaveSender> s(new LobbySaveSender());
  s->total_ = file.uncompressed_bytes;
  s->file_ = std::move(file);
  s->sha256_ = save_sha256;
  s->limits_ = limits;
  s->compressor_ = std::move(*compressor);
  s->read_buf_.resize(kReadBufBytes);
  if (sha256 != nullptr) {
    s->hasher_ = sha256->create_stream();
  }
  return s;
}

LobbySaveSender::Step LobbySaveSender::failed(LobbySaveError error) noexcept {
  error_ = error;
  done_ = true;
  return Step::Failed;
}

LobbySaveSender::Step LobbySaveSender::next(mf3::core::Bytes& out) {
  if (done_) {
    return Step::Failed;
  }
  if (end_pending_) {
    done_ = true;
    out.clear();
    return Step::End;
  }
  out.resize(limits_.chunk_bytes);
  std::size_t filled = 0;
  bool finished = false;
  while (filled < out.size()) {
    if (read_pos_ >= read_len_ && !eof_) {
      const auto got = file_.reader->read(read_buf_);
      if (!got) {
        return failed(LobbySaveError::ReadFailed);
      }
      if (*got == 0) {
        eof_ = true;
        if (read_ != total_) {
          return failed(LobbySaveError::ReadFailed);  // the file shrank after it was opened
        }
        if (hasher_ != nullptr && hasher_->finalize() != sha256_) {
          return failed(LobbySaveError::HashMismatch);  // the file changed after it was hashed
        }
      } else {
        read_ += *got;
        if (read_ > total_) {
          return failed(LobbySaveError::HashMismatch);  // the file grew after it was opened
        }
        if (hasher_ != nullptr) {
          hasher_->update(std::span<const std::uint8_t>(read_buf_).first(*got));
        }
        read_pos_ = 0;
        read_len_ = *got;
      }
    }
    const auto in =
        eof_ ? std::span<const std::uint8_t>{}
             : std::span<const std::uint8_t>(read_buf_).subspan(read_pos_, read_len_ - read_pos_);
    std::size_t consumed = 0;
    const auto step =
        compressor_->compress(in, consumed, std::span<std::uint8_t>(out).subspan(filled), eof_);
    if (!step) {
      return failed(LobbySaveError::ReadFailed);
    }
    read_pos_ += consumed;
    filled += step->bytes_written;
    if (step->finished) {
      finished = true;
      break;
    }
    if (consumed == 0 && step->bytes_written == 0 && !eof_) {
      break;  // defensive: the compressor wants more input than the reader gave
    }
  }
  if (filled > 0) {
    if (compressed_sent_ > limits_.max_compressed_bytes ||
        filled > limits_.max_compressed_bytes - compressed_sent_) {
      return failed(LobbySaveError::TooLarge);
    }
    out.resize(filled);
    compressed_sent_ += filled;
    end_pending_ = finished;  // the last bytes go out as a chunk; the next call reports End
    return Step::Chunk;
  }
  out.clear();
  if (finished) {
    done_ = true;
    return Step::End;
  }
  return failed(LobbySaveError::ReadFailed);
}

// ---- LobbySaveReceiver -----------------------------------------------------

std::optional<LobbySaveError> LobbySaveReceiver::create(const mf3::core::LobbySaveStart& start,
                                                        mf3::core::ILobbySaveSink& sink,
                                                        const mf3::core::ISha256& sha256,
                                                        const LobbySaveLimits& limits,
                                                        std::unique_ptr<LobbySaveReceiver>& out) {
  out.reset();
  if (start.uncompressed_bytes > limits.max_save_bytes) {
    return LobbySaveError::TooLarge;
  }
  auto decompressor = mf3::core::ZstdStreamDecompressor::create(start.uncompressed_bytes);
  auto hasher = sha256.create_stream();
  if (!decompressor || hasher == nullptr) {
    return LobbySaveError::WriteFailed;
  }
  auto file = sink.begin(start.save_sha256, start.uncompressed_bytes);
  if (!file || *file == nullptr) {
    return LobbySaveError::WriteFailed;
  }
  std::unique_ptr<LobbySaveReceiver> r(new LobbySaveReceiver());
  r->transfer_id_ = start.transfer_id;
  r->sha256_ = start.save_sha256;
  r->total_ = start.uncompressed_bytes;
  r->limits_ = limits;
  r->file_ = std::move(*file);
  r->hasher_ = std::move(hasher);
  r->decompressor_ = std::move(*decompressor);
  r->open_ = true;
  out = std::move(r);
  return std::nullopt;
}

LobbySaveReceiver::~LobbySaveReceiver() { abort(); }

void LobbySaveReceiver::abort() noexcept {
  if (open_ && file_ != nullptr) {
    file_->abort();
  }
  open_ = false;
}

std::optional<LobbySaveError> LobbySaveReceiver::failed(LobbySaveError error) noexcept {
  abort();
  return error;
}

std::optional<LobbySaveError> LobbySaveReceiver::on_chunk(const mf3::core::LobbySaveChunk& chunk) {
  if (!open_) {
    return LobbySaveError::BadStream;
  }
  if (chunk.transfer_id != transfer_id_ || chunk.data.empty() ||
      chunk.byte_offset != compressed_received_ || decompressor_->frame_finished()) {
    return failed(LobbySaveError::BadStream);
  }
  if (compressed_received_ > limits_.max_compressed_bytes ||
      chunk.data.size() > limits_.max_compressed_bytes - compressed_received_) {
    return failed(LobbySaveError::TooLarge);
  }
  if (out_buf_.size() != kDecompressBufBytes) {
    out_buf_.resize(kDecompressBufBytes);
  }
  std::size_t in_pos = 0;
  while (in_pos < chunk.data.size() || !decompressor_->frame_finished()) {
    std::size_t consumed = 0;
    const auto step = decompressor_->decompress(
        std::span<const std::uint8_t>(chunk.data).subspan(in_pos), consumed, out_buf_);
    if (!step) {
      return failed(step.error() == Errc::TooLarge ? LobbySaveError::TooLarge
                                                   : LobbySaveError::BadStream);
    }
    in_pos += consumed;
    if (step->bytes_written > 0) {
      const auto plain = std::span<const std::uint8_t>(out_buf_).first(step->bytes_written);
      hasher_->update(plain);
      if (!file_->write(plain)) {
        return failed(LobbySaveError::WriteFailed);
      }
      written_ += step->bytes_written;
    }
    if (step->frame_finished) {
      if (in_pos < chunk.data.size()) {
        return failed(LobbySaveError::BadStream);  // bytes after the end of the frame
      }
      break;
    }
    if (in_pos >= chunk.data.size() && step->bytes_written == 0) {
      break;
    }
  }
  compressed_received_ += chunk.data.size();
  return std::nullopt;
}

std::optional<LobbySaveError> LobbySaveReceiver::on_end(const mf3::core::LobbySaveEnd& end) {
  if (!open_) {
    return LobbySaveError::BadStream;
  }
  if (end.transfer_id != transfer_id_ || end.compressed_bytes != compressed_received_ ||
      !decompressor_->frame_finished() || written_ != total_) {
    return failed(LobbySaveError::BadStream);
  }
  if (end.save_sha256 != sha256_ || hasher_->finalize() != sha256_) {
    return failed(LobbySaveError::HashMismatch);
  }
  if (!file_->commit()) {
    return failed(LobbySaveError::WriteFailed);
  }
  open_ = false;
  return std::nullopt;
}

}  // namespace mf3::net::detail
