#pragma once

// IAutosaveWriter on the game's save facility (docs/AUTOSAVE_DESIGN.md P1): every peer writes its
// autosave through the same path, app.saveGame in the GUI Lua state via IGameSaveDriver (the
// SaveBridgeChannel of the resync), under the stem mf3_autosave_<slot>. The game's own autosave
// command of the host, held back by the gate, is dropped (DeferredStore::discard): our save
// replaces it, so the host and the clients produce their files the same way.
//
// Unverified in the game: that discarding the deferred GameSave leaves the game's autosave state
// (IsCurrentlySaving, the timer) sane, and that app.saveGame under that stem writes a file.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "mf3/bridge/deferred_add.hpp"
#include "mf3/bridge/save_provider.hpp"
#include "mf3/sync/autosave.hpp"

namespace mf3::bridge {

// The stem of the file of an autosave slot (valid for core::is_valid_save_stem).
[[nodiscard]] std::string autosave_stem(std::uint8_t slot);

class SaveChannelAutosaveWriter final : public mf3::sync::IAutosaveWriter {
 public:
  // True when no replayed command is still in flight. Null: always idle.
  using ReplayIdleFn = std::function<bool()>;

  // `driver` and `store` must outlive the writer.
  SaveChannelAutosaveWriter(IGameSaveDriver& driver, DeferredStore& store,
                            ReplayIdleFn replay_idle = nullptr);

  [[nodiscard]] bool replay_idle() const override;
  [[nodiscard]] mf3::core::Result<void> begin(const mf3::sync::AutosaveJob& job) override;
  [[nodiscard]] mf3::sync::SaveProgress poll() override;
  void cancel() noexcept override;
  void abandon(std::uint64_t local_token) noexcept override;

  // Transfer ids of autosaves have this bit set, so they never collide with a resync's.
  static constexpr std::uint64_t kTransferIdBit = std::uint64_t{1} << 63;

 private:
  IGameSaveDriver& driver_;
  DeferredStore& store_;
  ReplayIdleFn replay_idle_;
  std::uint64_t counter_ = 0;
  std::optional<std::uint64_t> active_;
};

}  // namespace mf3::bridge
