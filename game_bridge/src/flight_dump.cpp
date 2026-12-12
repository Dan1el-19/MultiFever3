#include "mf3/bridge/flight_dump.hpp"

#include <span>
#include <utility>

namespace mf3::bridge {

std::string flight_binary_name(std::uint32_t pid, std::uint32_t session) {
  return "flight_" + std::to_string(pid) + "_s" + std::to_string(session) + ".mf3l";
}

std::string flight_text_name(std::uint32_t pid, std::uint32_t session) {
  return "flight_" + std::to_string(pid) + "_s" + std::to_string(session) + ".txt";
}

FlightDumper::~FlightDumper() {
  {
    const std::lock_guard lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

bool FlightDumper::worth_writing(const mf3::sync::FlightRecorder& recorder) noexcept {
  return !recorder.records().empty() || recorder.desync().has_value();
}

FlightDumper::Signature FlightDumper::signature_of(const mf3::sync::FlightRecorder& recorder,
                                                   std::uint32_t session) noexcept {
  Signature signature;
  signature.session = session;
  signature.records = recorder.records().size();
  if (!recorder.records().empty())
    signature.last_tick = recorder.records().back().bundle.target_tick;
  signature.desync = recorder.desync().has_value();
  return signature;
}

void FlightDumper::say(const std::string& line) noexcept {
  try {
    if (log_) log_(line);
  } catch (...) {  // NOLINT(bugprone-empty-catch): a log line is never worth a crash
  }
}

void FlightDumper::submit(const mf3::sync::FlightRecorder& recorder, std::string_view reason,
                          std::uint32_t session) noexcept {
  try {
    if (!worth_writing(recorder)) return;
    Job job{.recorder = recorder, .reason = std::string(reason), .session = session};
    const std::lock_guard lock(mutex_);
    if (stopping_) return;
    if (!jobs_.empty() && jobs_.back().session == session) {
      jobs_.back() = std::move(job);
    } else {
      jobs_.push_back(std::move(job));
    }
    if (!started_) {
      started_ = true;
      try {
        worker_ = std::thread([this] { run(); });
      } catch (...) {
        started_ = false;
        jobs_.pop_back();
        stats_.failed += 1;
        return;
      }
    }
    wake_.notify_one();
  } catch (...) {  // NOLINT(bugprone-empty-catch): out of memory, the dump is lost
  }
}

void FlightDumper::run() noexcept {
  for (;;) {
    std::optional<Job> job;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [this] { return !jobs_.empty() || stopping_; });
      if (jobs_.empty()) return;  // stopping with nothing left
      job = std::move(jobs_.front());
      jobs_.pop_front();
      busy_ = true;
    }
    try {
      const std::lock_guard write(write_mutex_);
      write_locked(job->recorder, job->reason, job->session);
    } catch (...) {  // NOLINT(bugprone-empty-catch): the dump is lost, the game goes on
    }
    {
      const std::lock_guard lock(mutex_);
      busy_ = false;
    }
    idle_.notify_all();
  }
}

bool FlightDumper::write_locked(const mf3::sync::FlightRecorder& recorder, std::string_view reason,
                                std::uint32_t session) noexcept {
  try {
    const Signature signature = signature_of(recorder, session);
    if (written_ && *written_ == signature) {
      const std::lock_guard lock(mutex_);
      ++stats_.skipped_unchanged;
      return false;
    }
    bool ok = true;
    bool too_large = false;
    const auto binary = recorder.serialize();
    if (binary) {
      ok = sink_.replace(flight_binary_name(pid_, session), std::span<const std::uint8_t>(*binary));
    } else {
      too_large = true;  // a record does not fit the format: the text still tells the story
      ok = false;
    }
    const std::string text = recorder.format_text();
    const bool text_ok =
        sink_.replace(flight_text_name(pid_, session),
                      std::span<const std::uint8_t>(
                          reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    ok = ok && text_ok;
    {
      const std::lock_guard lock(mutex_);
      if (too_large) ++stats_.binary_too_large;
      if (ok) {
        ++stats_.written;
      } else {
        ++stats_.failed;
      }
    }
    if (ok) written_ = signature;
    say("sync: flight record written (" + std::string(reason) +
        "): " + flight_binary_name(pid_, session) + ", session=" + std::to_string(session) +
        ", ticks=" + std::to_string(signature.records) + (ok ? "" : ", INCOMPLETE") +
        (too_large ? ", binary too large" : ""));
    return ok;
  } catch (...) {
    return false;
  }
}

bool FlightDumper::write_now(const mf3::sync::FlightRecorder& recorder, std::string_view reason,
                             std::uint32_t session) noexcept {
  try {
    if (!worth_writing(recorder)) return false;
    const std::unique_lock write(write_mutex_, std::try_to_lock);
    if (!write.owns_lock()) return false;
    return write_locked(recorder, reason, session);
  } catch (...) {
    return false;
  }
}

void FlightDumper::wait_idle() noexcept {
  std::unique_lock lock(mutex_);
  idle_.wait(lock, [this] { return jobs_.empty() && !busy_; });
}

DumpStats FlightDumper::stats() const noexcept {
  const std::lock_guard lock(mutex_);
  return stats_;
}

}  // namespace mf3::bridge
