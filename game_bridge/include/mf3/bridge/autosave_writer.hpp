#pragma once

// IAutosaveWriter on the game's save facility (docs/AUTOSAVE_DESIGN.md P1): every peer writes its
// autosave through the same path, app.saveGame in the GUI Lua state via IGameSaveDriver (the
// SaveBridgeChannel of the resync), under the stem mf3_autosave_<slot>. The game's own autosave
// command, held back by the gate, is NOT dropped: dropping it left the game's autosave busy
// ([GRA] 2026-12-06, D-103). The controller releases it (release_game_save) when the synchronised
// save is over, so the game completes its own autosave and orders the next one.
//
// Unverified in the game: that releasing the held GameSave after our save completes the game's
// autosave state (IsCurrentlySaving, the timer).

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/bridge/config.hpp"
#include "mf3/bridge/deferred_add.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/sync/autosave.hpp"

namespace mf3::bridge {

// The stem of the file of an autosave slot (valid for core::is_valid_save_stem):
// mf3_autosave_<slot>, or mf3_autosave_<tag>_<slot> with a tag. The tag keeps two instances that
// share one save folder (two games on one PC) off each other's files (D-93).
[[nodiscard]] std::string autosave_stem(std::uint8_t slot, std::string_view tag = {});

struct AutosaveWriterOptions {
  // Part of the file stem, see autosave_stem(). Empty: none.
  std::string tag;
  // Folder the game writes <stem>.sav to. When set, a save the game reports as done counts only
  // once the file is there, is not empty and was written after begin(): the game's callback
  // reports success even when the write itself failed (rename error, [GRA] 2026-12-05).
  std::filesystem::path save_dir;
  // How long the file may lag behind the callback before the save counts as failed.
  std::chrono::milliseconds verify_timeout{3000};
  // D-155: how the writer tells that the game's own save, started by release_game_save(), has
  // ended. The game's own files start with this prefix (case ignored) and end in ".sav" in
  // `save_dir`; the save counts as over when such a file newer than the release stopped changing
  // for `native_settle`. Without `save_dir` a fixed `native_fallback` is waited.
  std::string native_prefix = "autosave";
  std::chrono::milliseconds native_settle{1500};
  // No such file appeared by then: the command wrote nothing (or somewhere else), stop waiting.
  std::chrono::milliseconds native_appear{15000};
  std::chrono::milliseconds native_fallback{8000};
  // Diagnostics (the reason of a failed file check). May be empty.
  std::function<void(const std::string&)> log;
};

// The game's own save released by release_game_save() while we wait for it to end (D-155).
struct NativeSave {
  std::chrono::steady_clock::time_point since{};
  std::filesystem::file_time_type since_file{};
  std::optional<std::chrono::steady_clock::time_point> changed_at;
  std::uintmax_t size = 0;
  std::filesystem::file_time_type written{};
  bool seen = false;
};

class SaveChannelAutosaveWriter final : public mf3::sync::IAutosaveWriter {
 public:
  // True when no replayed command is still in flight. Null: always idle.
  using ReplayIdleFn = std::function<bool()>;

  // `driver` and `store` must outlive the writer.
  SaveChannelAutosaveWriter(IGameSaveDriver& driver, DeferredStore& store,
                            ReplayIdleFn replay_idle = nullptr, AutosaveWriterOptions options = {});

  [[nodiscard]] bool replay_idle() const override;
  [[nodiscard]] mf3::core::Result<void> begin(const mf3::sync::AutosaveJob& job) override;
  [[nodiscard]] mf3::sync::SaveProgress poll() override;
  void cancel() noexcept override;
  void release_game_save(std::uint64_t local_token) noexcept override;
  void drop_game_save(std::uint64_t local_token) noexcept override;
  [[nodiscard]] bool game_save_busy() override;

  // Transfer ids of autosaves have this bit set, so they never collide with a resync's.
  static constexpr std::uint64_t kTransferIdBit = std::uint64_t{1} << 63;

 private:
  IGameSaveDriver& driver_;
  DeferredStore& store_;
  ReplayIdleFn replay_idle_;
  AutosaveWriterOptions options_;
  std::uint64_t counter_ = 0;
  std::optional<std::uint64_t> active_;
  // File check (options_.save_dir set): the file of the running save and when it must be newer.
  std::filesystem::path expected_file_;
  std::filesystem::file_time_type begun_at_;
  std::optional<std::chrono::steady_clock::time_point> reported_done_;
  // The game's own save released by release_game_save() (D-155).
  std::optional<NativeSave> native_;
};

}  // namespace mf3::bridge
