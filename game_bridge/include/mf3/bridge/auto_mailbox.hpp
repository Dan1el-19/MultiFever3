#pragma once

// Mailbox between the two Lua states of one game process, for the in-game test automation
// (docs/testing/BUILD_SUITE.md, D-122). The test driver runs in the `--script` state (it can load
// saves and quit the game, but it is not known to see the build API of the GUI state); the build
// agent of mod/mf3_bridge runs in the GUI state (where the builds of the player run). They share
// no Lua memory, so the process-wide bridge carries short text lines between them:
//   driver --job--> agent      (a build or probe request)
//   agent  --result--> driver  (its outcome)
// Portable (no game or Windows types), bounded, thread-safe. Off unless `auto_jobs=1`.

#include <cstddef>
#include <deque>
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
  [[nodiscard]] std::optional<std::string> take_result() { return take(results_); }

  [[nodiscard]] std::size_t pending_jobs() const {
    const std::lock_guard lock(mutex_);
    return jobs_.size();
  }
  [[nodiscard]] std::size_t pending_results() const {
    const std::lock_guard lock(mutex_);
    return results_.size();
  }

 private:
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
  std::deque<std::string> results_;
};

}  // namespace mf3::bridge
