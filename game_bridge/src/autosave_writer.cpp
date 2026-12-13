#include "mf3/bridge/autosave_writer.hpp"

#include <cctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#include "mf3/bridge/config.hpp"

namespace mf3::bridge {

namespace {

// The clocks of the file system and of this process are not read at the same instant; a file
// older than begin() by more than this is the previous save of the slot, not this one.
constexpr std::chrono::seconds kClockSlack{2};

}  // namespace

std::string autosave_stem(std::uint8_t slot, std::string_view tag) {
  std::string stem = "mf3_autosave_";
  if (!tag.empty()) {
    stem.append(tag);
    stem.push_back('_');
  }
  stem += std::to_string(slot);
  return stem;
}

SaveChannelAutosaveWriter::SaveChannelAutosaveWriter(IGameSaveDriver& driver, DeferredStore& store,
                                                     ReplayIdleFn replay_idle,
                                                     AutosaveWriterOptions options)
    : driver_(driver),
      store_(store),
      replay_idle_(std::move(replay_idle)),
      options_(std::move(options)) {
  if (!options_.tag.empty() && !is_valid_autosave_tag(options_.tag)) {
    options_.tag.clear();  // config.cpp checks it too; a bad tag must never reach the game
  }
}

bool SaveChannelAutosaveWriter::replay_idle() const { return !replay_idle_ || replay_idle_(); }

mf3::core::Result<void> SaveChannelAutosaveWriter::begin(const mf3::sync::AutosaveJob& job) {
  // job.local_token (the game's own held command) stays in the store: the controller releases it
  // once the save is over (D-103).
  if (active_) {
    driver_.cancel_save(*active_);
    active_.reset();
  }
  reported_done_.reset();
  SaveRequest request;
  request.transfer_id = kTransferIdBit | ++counter_;
  request.save_name = autosave_stem(job.what.slot, options_.tag);
  request.suggested_tick = job.tick;
  if (!options_.save_dir.empty()) {
    expected_file_ = options_.save_dir / (request.save_name + ".sav");
    begun_at_ = std::filesystem::file_time_type::clock::now();
  } else {
    expected_file_.clear();
  }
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
  if (*state != GameOpState::Succeeded) {
    return mf3::sync::SaveProgress::Running;
  }
  if (expected_file_.empty()) {
    active_.reset();
    return mf3::sync::SaveProgress::Done;
  }
  // The game said "saved". Believe it only when the file is there.
  const auto now = std::chrono::steady_clock::now();
  if (!reported_done_) {
    reported_done_ = now;
  }
  std::error_code ec;
  const auto size = std::filesystem::file_size(expected_file_, ec);
  const char* problem = nullptr;
  if (ec) {
    problem = "missing";
  } else if (size == 0) {
    problem = "empty";
  } else {
    const auto written = std::filesystem::last_write_time(expected_file_, ec);
    if (ec) {
      problem = "unreadable";
    } else if (written + kClockSlack < begun_at_) {
      problem = "stale";  // the previous save of this slot
    }
  }
  if (problem == nullptr) {
    active_.reset();
    return mf3::sync::SaveProgress::Done;
  }
  if (now - *reported_done_ < options_.verify_timeout) {
    return mf3::sync::SaveProgress::Running;
  }
  if (options_.log) {
    options_.log(std::string("autosave: the game reported the save done but the file is ") +
                 problem + ": " + expected_file_.string());
  }
  active_.reset();
  return mf3::sync::SaveProgress::Failed;
}

void SaveChannelAutosaveWriter::cancel() noexcept {
  if (active_) {
    driver_.cancel_save(*active_);
    active_.reset();
  }
}

void SaveChannelAutosaveWriter::release_game_save(std::uint64_t local_token) noexcept {
  // Experimental (D-103): the game's own GameSave command runs and writes its own autosave. The
  // game asserted IsCurrentlySaving() right after it ([GRA] 2026-12-07).
  if (local_token != 0) {
    store_.release(local_token);
    if (!native_) {
      native_.emplace();
      native_->since = std::chrono::steady_clock::now();
      native_->since_file = std::filesystem::file_time_type::clock::now();
    }
  }
}

bool SaveChannelAutosaveWriter::game_save_busy() {
  if (!native_) return false;
  const auto now = std::chrono::steady_clock::now();
  const auto idle = [&] {
    native_.reset();
    return false;
  };
  if (options_.save_dir.empty()) {
    return now - native_->since < options_.native_fallback ? true : idle();
  }
  // Newest file of the game's own autosaves written after the release.
  std::error_code ec;
  std::uintmax_t size = 0;
  std::filesystem::file_time_type written{};
  bool found = false;
  for (std::filesystem::directory_iterator it(options_.save_dir, ec), end; !ec && it != end;
       it.increment(ec)) {
    const auto& path = it->path();
    if (path.extension() != ".sav") continue;
    std::string name = path.stem().string();
    if (name.size() < options_.native_prefix.size()) continue;
    bool match = true;
    for (std::size_t i = 0; i < options_.native_prefix.size() && match; ++i) {
      match = std::tolower(static_cast<unsigned char>(name[i])) ==
              std::tolower(static_cast<unsigned char>(options_.native_prefix[i]));
    }
    if (!match) continue;
    std::error_code file_ec;
    const auto time = std::filesystem::last_write_time(path, file_ec);
    if (file_ec || time + kClockSlack < native_->since_file) continue;
    if (!found || time > written) {
      written = time;
      size = std::filesystem::file_size(path, file_ec);
      found = true;
    }
  }
  if (!found) {
    return now - native_->since < options_.native_appear ? true : idle();
  }
  if (!native_->seen || size != native_->size || written != native_->written) {
    native_->seen = true;
    native_->size = size;
    native_->written = written;
    native_->changed_at = now;
    return true;
  }
  return now - *native_->changed_at < options_.native_settle ? true : idle();
}

void SaveChannelAutosaveWriter::drop_game_save(std::uint64_t local_token) noexcept {
  // The default (D-84): our save replaces the game's own; the command is forgotten, never run.
  if (local_token != 0) {
    store_.discard(local_token);
  }
}

}  // namespace mf3::bridge
