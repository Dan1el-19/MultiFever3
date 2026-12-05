#include "mf3/bridge/autosave_writer.hpp"

#include <utility>

namespace mf3::bridge {

std::string autosave_stem(std::uint8_t slot) { return "mf3_autosave_" + std::to_string(slot); }

SaveChannelAutosaveWriter::SaveChannelAutosaveWriter(IGameSaveDriver& driver, DeferredStore& store,
                                                     ReplayIdleFn replay_idle)
    : driver_(driver), store_(store), replay_idle_(std::move(replay_idle)) {}

bool SaveChannelAutosaveWriter::replay_idle() const { return !replay_idle_ || replay_idle_(); }

mf3::core::Result<void> SaveChannelAutosaveWriter::begin(const mf3::sync::AutosaveJob& job) {
  // The game's own autosave is replaced by ours, on every outcome of this call.
  if (job.local_token != 0) {
    store_.discard(job.local_token);
  }
  if (active_) {
    driver_.cancel_save(*active_);
    active_.reset();
  }
  SaveRequest request;
  request.transfer_id = kTransferIdBit | ++counter_;
  request.save_name = autosave_stem(job.what.slot);
  request.suggested_tick = job.tick;
  if (auto started = driver_.start_save(request); !started) {
    return started;
  }
  active_ = request.transfer_id;
  return {};
}

mf3::sync::SaveProgress SaveChannelAutosaveWriter::poll() {
  if (!active_) {
    return mf3::sync::SaveProgress::Failed;
  }
  const auto state = driver_.poll_save(*active_);
  if (!state || *state == GameOpState::Failed) {
    active_.reset();
    return mf3::sync::SaveProgress::Failed;
  }
  if (*state == GameOpState::Succeeded) {
    active_.reset();
    return mf3::sync::SaveProgress::Done;
  }
  return mf3::sync::SaveProgress::Running;
}

void SaveChannelAutosaveWriter::cancel() noexcept {
  if (active_) {
    driver_.cancel_save(*active_);
    active_.reset();
  }
}

void SaveChannelAutosaveWriter::abandon(std::uint64_t local_token) noexcept {
  // Skipped: the game's own request ends without a file (same as a rejected command).
  if (local_token != 0) {
    store_.discard(local_token);
  }
}

}  // namespace mf3::bridge
