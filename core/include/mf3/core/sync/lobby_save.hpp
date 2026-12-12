#pragma once

// Save transfer in the lobby (D-128): the host streams the save it selected for the lobby to a
// client that does not have it; the client stores it as an ordinary save file and loads it later
// like any other save (after LOBBY_START). Implemented by game_bridge/ on top of the save folder
// and by fakes in tests. Unlike ISaveProvider there is no capture and no load: the save already
// exists on the host's disk and the client only writes it.

#include <cstdint>
#include <memory>
#include <span>

#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

struct LobbySaveSourceFile {
  std::unique_ptr<ISaveReader> reader;  // reads exactly `uncompressed_bytes`, then 0
  std::uint64_t uncompressed_bytes = 0;
};

// Host side. Must outlive the LockstepHost it is attached to.
class ILobbySaveSource {
 public:
  ILobbySaveSource() = default;
  ILobbySaveSource(const ILobbySaveSource&) = delete;
  ILobbySaveSource& operator=(const ILobbySaveSource&) = delete;
  ILobbySaveSource(ILobbySaveSource&&) = delete;
  ILobbySaveSource& operator=(ILobbySaveSource&&) = delete;
  virtual ~ILobbySaveSource() = default;

  // Opens an independent reader over the lobby save whose content hash is `save_sha256`. Fails
  // with NotFound when the source has no such save (none selected, or another one). The host
  // hashes what it streams (when it has an ISha256) and aborts the transfer on a mismatch, so a
  // file that changed after it was hashed is never delivered as the announced save.
  [[nodiscard]] virtual Result<LobbySaveSourceFile> open(const Hash256& save_sha256) = 0;
};

// Client side: one received save, written while the transfer runs.
class ILobbySaveFile {
 public:
  ILobbySaveFile() = default;
  ILobbySaveFile(const ILobbySaveFile&) = delete;
  ILobbySaveFile& operator=(const ILobbySaveFile&) = delete;
  ILobbySaveFile(ILobbySaveFile&&) = delete;
  ILobbySaveFile& operator=(ILobbySaveFile&&) = delete;
  virtual ~ILobbySaveFile() = default;

  // Appends decompressed save bytes in order.
  [[nodiscard]] virtual Result<void> write(std::span<const std::uint8_t> data) = 0;
  // Every byte arrived and hashed to the announced save_sha256: make the save visible (for
  // example, rename a temporary file into the save folder).
  [[nodiscard]] virtual Result<void> commit() = 0;
  // The transfer failed or was cancelled: remove whatever was written.
  virtual void abort() noexcept = 0;
};

// Client side. Must outlive the LockstepClient it is attached to.
class ILobbySaveSink {
 public:
  ILobbySaveSink() = default;
  ILobbySaveSink(const ILobbySaveSink&) = delete;
  ILobbySaveSink& operator=(const ILobbySaveSink&) = delete;
  ILobbySaveSink(ILobbySaveSink&&) = delete;
  ILobbySaveSink& operator=(ILobbySaveSink&&) = delete;
  virtual ~ILobbySaveSink() = default;

  // Starts storing the save `save_sha256` of `uncompressed_bytes` bytes.
  [[nodiscard]] virtual Result<std::unique_ptr<ILobbySaveFile>> begin(
      const Hash256& save_sha256, std::uint64_t uncompressed_bytes) = 0;
};

}  // namespace mf3::core
