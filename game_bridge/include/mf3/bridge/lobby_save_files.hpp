#pragma once

// The save folder side of the save transfer in the lobby (D-128, D-129): the host reads the save
// it selected, the join writes the save it received. Both run on the lobby's pump thread
// (NetMenuLobby), under its lock; neither is thread safe on its own.
//
// The join never overwrites a save: the received file is written next to the saves as
// `<name>.sav.mf3part` and renamed, after the SHA-256 matched, to `<name>.sav` when no such file
// exists, otherwise to `<name> (mf3).sav`, `<name> (mf3 2).sav`, ... A save of the same name with
// another content is exactly why the transfer runs, so it is left alone.
//
// Portable (std::filesystem), no game headers. Nothing here has run in the game.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "mf3/core/sync/lobby_save.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

// Host: serves one save file under one hash. open() for another hash is NotFound; a file that
// cannot be opened is NotFound too (the host then refuses with UNAVAILABLE / READ_FAILED).
class FileLobbySaveSource final : public mf3::core::ILobbySaveSource {
 public:
  FileLobbySaveSource(std::filesystem::path file, const mf3::core::Hash256& save_sha256);

  [[nodiscard]] mf3::core::Result<mf3::core::LobbySaveSourceFile> open(
      const mf3::core::Hash256& save_sha256) override;

 private:
  std::filesystem::path file_;
  mf3::core::Hash256 sha256_{};
};

// Join: a sink that knows the menu's save names (NetMenuLobby uses this, tests fake it).
class IMenuSaveSink : public mf3::core::ILobbySaveSink {
 public:
  // The host's save name (LOBBY_STATE), set before each request.
  virtual void set_save_name(std::string name) = 0;
  // The save name (file stem, as the menu names saves) of the last committed transfer.
  [[nodiscard]] virtual std::optional<std::string> saved_name() const = 0;
};

// Join: writes received saves into `save_dir` under the name set_save_name() gave last.
class FolderLobbySaveSink final : public IMenuSaveSink {
 public:
  explicit FolderLobbySaveSink(std::filesystem::path save_dir);

  // A name menu_save_file() refuses makes begin() fail.
  void set_save_name(std::string name) override;

  [[nodiscard]] mf3::core::Result<std::unique_ptr<mf3::core::ILobbySaveFile>> begin(
      const mf3::core::Hash256& save_sha256, std::uint64_t uncompressed_bytes) override;

  [[nodiscard]] std::optional<std::string> saved_name() const override { return saved_name_; }

 private:
  std::filesystem::path dir_;
  std::string name_;
  std::optional<std::string> saved_name_;
};

}  // namespace mf3::bridge
