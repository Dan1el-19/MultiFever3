#pragma once

// Mailbox between the two Lua states of one game process, for the in-game test automation
// (docs/testing/BUILD_SUITE.md, D-122). The test driver runs in the `--script` state (it can load
// saves and quit the game, but it is not known to see the build API of the GUI state); the build
// agent of mod/mf3_bridge runs in the GUI state (where the builds of the player run). They share
// no Lua memory, so the process-wide bridge carries short text lines between them:
//   driver --job--> agent      (a build or probe request)
//   agent  --result--> driver  (its outcome)
// The process outlives the world: a resync or a world change reloads the GUI Lua state and with it
// the build agent. The agent therefore keeps its plan (the planned sites, the job in flight) in a
// few named text slots here and reads them back when it starts again (D-133). A second job queue
// serves the automation agent of the main-menu tile (mod/mf3_menu, D-145): the menu Lua state and
// the GUI state of a world can both be alive (a load started from the menu), so each agent takes
// only its own queue and never a job meant for the other; both answer into the one result queue.
// Portable (no game or Windows types), bounded, thread-safe. Off unless `auto_jobs=1`.

#include <cstddef>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace mf3::bridge {

class AutoMailbox {
 public:
  static constexpr std::size_t kMaxLineBytes = 1800;
  static constexpr std::size_t kMaxJobs = 64;
  static constexpr std::size_t kMaxResults = 512;
  static constexpr std::size_t kMaxStateSlots = 8;
  static constexpr std::size_t kMaxSlotName = 16;

  explicit AutoMailbox(bool enabled = false) noexcept : enabled_(enabled) {}

  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  // Printable ASCII only (anything else becomes '?'), cut at kMaxLineBytes.
  [[nodiscard]] static std::string sanitize(std::string_view text) {
    std::string out;
    out.reserve(text.size() < kMaxLineBytes ? text.size() : kMaxLineBytes);
    for (const char c : text) {
      if (out.size() >= kMaxLineBytes) break;
      const auto u = static_cast<unsigned char>(c);
      out.push_back((u >= 0x20U && u < 0x7FU) ? c : '?');
    }
    return out;
  }

  // False when the mailbox is off or the queue is full.
  [[nodiscard]] bool put_job(std::string_view text) { return put(jobs_, kMaxJobs, text); }
  [[nodiscard]] bool put_result(std::string_view text) { return put(results_, kMaxResults, text); }
  [[nodiscard]] std::optional<std::string> take_job() { return take(jobs_); }
  // Jobs for the main-menu agent (D-145): a separate first-in first-out queue of the same size.
  [[nodiscard]] bool put_menu_job(std::string_view text) { return put(menu_jobs_, kMaxJobs, text); }
  [[nodiscard]] std::optional<std::string> take_menu_job() { return take(menu_jobs_); }
  [[nodiscard]] std::optional<std::string> take_result() { return take(results_); }

  // Named slot that survives a reload of the Lua state: `name` is 1..kMaxSlotName of [a-z0-9_]; an
  // empty text clears the slot. False when the mailbox is off, the name is not valid or all slots
  // are taken.
  [[nodiscard]] bool set_state(std::string_view name, std::string_view text) {
    if (!enabled_ || !valid_slot(name)) return false;
    std::string line = sanitize(text);
    const std::lock_guard lock(mutex_);
    const std::string key(name);
    if (line.empty()) {
      state_.erase(key);
      return true;
    }
    if (state_.size() >= kMaxStateSlots && state_.find(key) == state_.end()) return false;
    state_[key] = std::move(line);
    return true;
  }
  [[nodiscard]] std::optional<std::string> get_state(std::string_view name) const {
    if (!enabled_ || !valid_slot(name)) return std::nullopt;
    const std::lock_guard lock(mutex_);
    const auto it = state_.find(std::string(name));
    if (it == state_.end()) return std::nullopt;
    return it->second;
  }

  [[nodiscard]] std::size_t pending_jobs() const {
    const std::lock_guard lock(mutex_);
    return jobs_.size();
  }
  [[nodiscard]] std::size_t pending_menu_jobs() const {
    const std::lock_guard lock(mutex_);
    return menu_jobs_.size();
  }
  [[nodiscard]] std::size_t pending_results() const {
    const std::lock_guard lock(mutex_);
    return results_.size();
  }

 private:
  [[nodiscard]] static bool valid_slot(std::string_view name) noexcept {
    if (name.empty() || name.size() > kMaxSlotName) return false;
    for (const char c : name) {
      const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      if (!ok) return false;
    }
    return true;
  }
  bool put(std::deque<std::string>& q, std::size_t cap, std::string_view text) {
    if (!enabled_) return false;
    std::string line = sanitize(text);
    const std::lock_guard lock(mutex_);
    if (q.size() >= cap) return false;
    q.push_back(std::move(line));
    return true;
  }
  std::optional<std::string> take(std::deque<std::string>& q) {
    if (!enabled_) return std::nullopt;
    const std::lock_guard lock(mutex_);
    if (q.empty()) return std::nullopt;
    std::string line = std::move(q.front());
    q.pop_front();
    return line;
  }

  bool enabled_;
  mutable std::mutex mutex_;
  std::deque<std::string> jobs_;
  std::deque<std::string> menu_jobs_;
  std::deque<std::string> results_;
  std::map<std::string, std::string> state_;
};

}  // namespace mf3::bridge
