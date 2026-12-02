#pragma once

// Abstract save capture / load bridge used by LockstepHost and LockstepClient
// during v1 full-save resync after a desync. Implemented by game_bridge/ on top
// of TF3's official save/load API and by fakes in tests.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "mf3/core/types.hpp"

namespace mf3::core {

// Maximum length of a resync save stem (ASCII only: TF3 save loader can misbehave on
// non-ASCII characters and we never allow path separators or traversal).
inline constexpr std::size_t kMaxSaveStemLength = 64;

// True when `stem` is non-empty, <= kMaxSaveStemLength, and contains only ASCII letters,
// digits, '_' or '-'.
[[nodiscard]] bool is_valid_save_stem(std::string_view stem) noexcept;

// Canonical ASCII stem for a resync snapshot file: "mf3_resync_<pid>_<transfer_id>".
[[nodiscard]] std::string format_resync_save_stem(std::uint32_t pid, std::uint64_t transfer_id);

struct SaveMetadata {
  Tick start_tick = 0;
  std::uint64_t uncompressed_bytes = 0;
  Hash256 save_sha256{};

  friend bool operator==(const SaveMetadata&, const SaveMetadata&) = default;
};

// Independent sequential reader over a captured save snapshot. One instance is
// opened per resyncing client so peers can stream at different speeds.
class ISaveReader {
 public:
  ISaveReader() = default;
  ISaveReader(const ISaveReader&) = delete;
  ISaveReader& operator=(const ISaveReader&) = delete;
  ISaveReader(ISaveReader&&) = delete;
  ISaveReader& operator=(ISaveReader&&) = delete;
  virtual ~ISaveReader() = default;

  // Reads up to dst.size() uncompressed save bytes. Returns 0 on clean EOF.
  [[nodiscard]] virtual Result<std::size_t> read(std::span<std::uint8_t> dst) = 0;
};

// Client-side save receiver and loader for one resync transfer.
class ISaveWriter {
 public:
  ISaveWriter() = default;
  ISaveWriter(const ISaveWriter&) = delete;
  ISaveWriter& operator=(const ISaveWriter&) = delete;
  ISaveWriter(ISaveWriter&&) = delete;
  ISaveWriter& operator=(ISaveWriter&&) = delete;
  virtual ~ISaveWriter() = default;

  // Appends verified decompressed save bytes while streaming chunks.
  [[nodiscard]] virtual Result<void> write(std::span<const std::uint8_t> data) = 0;

  // Starts loading the received save into the game after all bytes arrived and
  // the streaming SHA-256 matched `meta.save_sha256`.
  [[nodiscard]] virtual Result<void> begin_load(const SaveMetadata& meta, WorldNonce new_nonce) = 0;

  // Polls non-blocking load progress. Returns nullopt while loading is still in
  // progress, the loaded save SHA-256 once loaded, or an error on failure.
  [[nodiscard]] virtual Result<std::optional<Hash256>> poll_load() = 0;

  // Cleans up any staged/temporary save state when resync fails or times out.
  virtual void abort() noexcept = 0;
};

// Host + client save abstraction. All methods must be non-blocking so the
// network tick loop keeps processing heartbeats and frames. Host side order:
// begin_capture/poll_capture -> open_reader (per client) -> begin_host_load/poll_host_load
// -> release_snapshot. The provider must outlive the LockstepHost / LockstepClient using it.
class ISaveProvider {
 public:
  ISaveProvider() = default;
  ISaveProvider(const ISaveProvider&) = delete;
  ISaveProvider& operator=(const ISaveProvider&) = delete;
  ISaveProvider(ISaveProvider&&) = delete;
  ISaveProvider& operator=(ISaveProvider&&) = delete;
  virtual ~ISaveProvider() = default;

  // Host: initiates saving the authoritative world state for `transfer_id`.
  [[nodiscard]] virtual Result<void> begin_capture(std::uint64_t transfer_id, Tick suggested_tick,
                                                   WorldNonce new_nonce) = 0;

  // Host: polls non-blocking capture completion. Returns nullopt while saving,
  // SaveMetadata once ready to stream, or an error on capture failure.
  [[nodiscard]] virtual Result<std::optional<SaveMetadata>> poll_capture(
      std::uint64_t transfer_id) = 0;

  // Host: starts loading the captured save into the host's own game so the host world
  // matches what clients load. Called after every resyncing client sent RESYNC_READY and
  // before SESSION_START. Default: no-op (host keeps its live world).
  [[nodiscard]] virtual Result<void> begin_host_load(std::uint64_t transfer_id,
                                                     const SaveMetadata& meta,
                                                     WorldNonce new_nonce) {
    (void)transfer_id;
    (void)meta;
    (void)new_nonce;
    return {};
  }

  // Host: polls the host-side load. nullopt while loading, the loaded save SHA-256 when
  // done, an error on failure (the host then aborts the resync). Default: done
  // immediately with meta.save_sha256.
  [[nodiscard]] virtual Result<std::optional<Hash256>> poll_host_load(std::uint64_t transfer_id,
                                                                      const SaveMetadata& meta) {
    (void)transfer_id;
    return std::optional<Hash256>{meta.save_sha256};
  }

  // Host: opens an independent reader cursor for a single peer.
  [[nodiscard]] virtual Result<std::unique_ptr<ISaveReader>> open_reader(
      std::uint64_t transfer_id) = 0;

  // Host: releases snapshot resources once all peers finished or aborted.
  virtual void release_snapshot(std::uint64_t transfer_id) noexcept { (void)transfer_id; }

  // Client: opens a writer for an incoming resync transfer.
  [[nodiscard]] virtual Result<std::unique_ptr<ISaveWriter>> begin_receive(
      std::uint64_t transfer_id, const SaveMetadata& expected_meta, WorldNonce new_nonce) = 0;
};

}  // namespace mf3::core
