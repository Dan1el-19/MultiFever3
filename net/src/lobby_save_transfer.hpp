#pragma once

// Internal to mf3_net: the two ends of one lobby save transfer (D-128), without any framing or
// session state. LockstepHost owns one LobbySaveSender per client that asked for the save,
// LockstepClient at most one LobbySaveReceiver. The stream is one zstd frame of the save file,
// as in a resync, so the compressor, the decompressor and the size limits are the same.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "mf3/core/hash.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/sync/lobby_save.hpp"
#include "mf3/core/sync/resync_codec.hpp"
#include "mf3/core/types.hpp"

namespace mf3::net::detail {

struct LobbySaveLimits {
  std::size_t chunk_bytes = std::size_t{128} * 1024;  // compressed bytes per LOBBY_SAVE_CHUNK
  std::uint64_t max_save_bytes = std::uint64_t{512} * 1024 * 1024;
  std::uint64_t max_compressed_bytes = std::uint64_t{576} * 1024 * 1024;
  int compression_level = mf3::core::kDefaultResyncCompressionLevel;
};

class LobbySaveSender {
 public:
  // The source file is read and compressed lazily by next(). `sha256` may be nullptr (no
  // verification of what is read).
  [[nodiscard]] static mf3::core::Result<std::unique_ptr<LobbySaveSender>> create(
      mf3::core::LobbySaveSourceFile file, const mf3::core::Hash256& save_sha256,
      const mf3::core::ISha256* sha256, const LobbySaveLimits& limits);

  enum class Step : std::uint8_t {
    Chunk,   // `out` holds the next compressed bytes (1 .. chunk_bytes)
    End,     // the stream is complete; compressed_sent() is its size
    Failed,  // error() says why; nothing more to send
  };
  // Produces the next step. Blocks only for the reader's read() calls.
  [[nodiscard]] Step next(mf3::core::Bytes& out);

  [[nodiscard]] mf3::core::LobbySaveError error() const noexcept { return error_; }
  [[nodiscard]] std::uint64_t uncompressed_bytes() const noexcept { return total_; }
  [[nodiscard]] std::uint64_t compressed_sent() const noexcept { return compressed_sent_; }
  [[nodiscard]] std::uint64_t uncompressed_read() const noexcept { return read_; }

 private:
  LobbySaveSender() = default;
  Step failed(mf3::core::LobbySaveError error) noexcept;

  mf3::core::LobbySaveSourceFile file_;
  mf3::core::Hash256 sha256_{};
  std::unique_ptr<mf3::core::ISha256Stream> hasher_;
  std::unique_ptr<mf3::core::ZstdStreamCompressor> compressor_;
  LobbySaveLimits limits_;
  mf3::core::Bytes read_buf_;
  std::size_t read_pos_ = 0;
  std::size_t read_len_ = 0;
  bool eof_ = false;
  bool end_pending_ = false;
  bool done_ = false;
  std::uint64_t total_ = 0;
  std::uint64_t read_ = 0;
  std::uint64_t compressed_sent_ = 0;
  mf3::core::LobbySaveError error_ = mf3::core::LobbySaveError::Cancelled;
};

class LobbySaveReceiver {
 public:
  // Opens the sink for the transfer `start` announces. Fails (with the error to report to the
  // host) when the announced size is over `limits.max_save_bytes` or the sink refuses.
  [[nodiscard]] static std::optional<mf3::core::LobbySaveError> create(
      const mf3::core::LobbySaveStart& start, mf3::core::ILobbySaveSink& sink,
      const mf3::core::ISha256& sha256, const LobbySaveLimits& limits,
      std::unique_ptr<LobbySaveReceiver>& out);

  ~LobbySaveReceiver();
  LobbySaveReceiver(const LobbySaveReceiver&) = delete;
  LobbySaveReceiver& operator=(const LobbySaveReceiver&) = delete;
  LobbySaveReceiver(LobbySaveReceiver&&) = delete;
  LobbySaveReceiver& operator=(LobbySaveReceiver&&) = delete;

  // nullopt: accepted. Otherwise the transfer failed (the file is aborted).
  [[nodiscard]] std::optional<mf3::core::LobbySaveError> on_chunk(
      const mf3::core::LobbySaveChunk& chunk);
  // nullopt: the save is complete, verified and committed.
  [[nodiscard]] std::optional<mf3::core::LobbySaveError> on_end(const mf3::core::LobbySaveEnd& end);
  // Removes the partial file (idempotent; also done by the destructor of an unfinished transfer).
  void abort() noexcept;

  [[nodiscard]] std::uint64_t transfer_id() const noexcept { return transfer_id_; }
  [[nodiscard]] const mf3::core::Hash256& save_sha256() const noexcept { return sha256_; }
  [[nodiscard]] std::uint64_t uncompressed_bytes() const noexcept { return total_; }
  [[nodiscard]] std::uint64_t received_bytes() const noexcept { return written_; }

 private:
  LobbySaveReceiver() = default;
  std::optional<mf3::core::LobbySaveError> failed(mf3::core::LobbySaveError error) noexcept;

  std::uint64_t transfer_id_ = 0;
  mf3::core::Hash256 sha256_{};
  std::uint64_t total_ = 0;
  std::uint64_t written_ = 0;
  std::uint64_t compressed_received_ = 0;
  LobbySaveLimits limits_;
  std::unique_ptr<mf3::core::ILobbySaveFile> file_;
  std::unique_ptr<mf3::core::ISha256Stream> hasher_;
  std::unique_ptr<mf3::core::ZstdStreamDecompressor> decompressor_;
  mf3::core::Bytes out_buf_;
  bool open_ = false;  // the file exists and was neither committed nor aborted
};

}  // namespace mf3::net::detail
