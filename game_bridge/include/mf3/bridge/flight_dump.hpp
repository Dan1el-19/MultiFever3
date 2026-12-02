#pragma once

// Writes the black box (mf3::sync::FlightRecorder) to disk, for tools/mf3_logdiff
// (docs/LOGDIFF.md §4): `flight_<pid>.mf3l` (binary MF3L v1, FlightRecorder::serialize) and
// `flight_<pid>.txt` (FlightRecorder::format_text). The pid is in the name because two game
// instances share the folder.
//
// Threads. The recorder belongs to the UI thread (SyncRuntime::pump). `submit` copies it
// there (memory only, once per session end) and a worker thread serializes and writes, so
// the game thread never waits for the disk. `write_now` is for the process exit: the
// process is being torn down, the other threads are already gone, nothing can be started,
// so it writes on the calling thread (and gives up instead of waiting for a lock).
//
// Portable: the disk is behind IFileSink, so it is tested on every CI platform.

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include "mf3/sync/flight_recorder.hpp"

namespace mf3::bridge {

class IFileSink {
 public:
  virtual ~IFileSink() = default;
  // Replaces the file `name` (a bare file name in the sink's folder) with `data`; all or
  // nothing (the old content stays when this fails). False on any error. Never throws.
  virtual bool replace(std::string_view name, std::span<const std::uint8_t> data) noexcept = 0;
};

[[nodiscard]] std::string flight_binary_name(std::uint32_t pid);
[[nodiscard]] std::string flight_text_name(std::uint32_t pid);

struct DumpStats {
  std::uint64_t written = 0;           // dumps that reached the disk (both files)
  std::uint64_t failed = 0;            // dumps where a file could not be written
  std::uint64_t binary_too_large = 0;  // the binary log could not be serialized (text only)
  std::uint64_t skipped_unchanged = 0;
};

class FlightDumper {
 public:
  using LogFn = std::function<void(const std::string&)>;

  FlightDumper(IFileSink& sink, std::uint32_t pid, LogFn log) noexcept
      : sink_(sink), pid_(pid), log_(std::move(log)) {}
  ~FlightDumper();
  FlightDumper(const FlightDumper&) = delete;
  FlightDumper& operator=(const FlightDumper&) = delete;
  FlightDumper(FlightDumper&&) = delete;
  FlightDumper& operator=(FlightDumper&&) = delete;

  // Hands a copy of the recorder to the worker thread (started on first use). A newer
  // submit replaces one the worker has not taken yet. Nothing for an empty recorder.
  // Never throws, never blocks on the disk.
  void submit(const mf3::sync::FlightRecorder& recorder, std::string_view reason) noexcept;

  // Writes now on the calling thread. Skipped (and counted) when the same content was
  // written already. False: nothing written (empty, unchanged, busy or a disk error).
  bool write_now(const mf3::sync::FlightRecorder& recorder, std::string_view reason) noexcept;

  // Waits until the worker has nothing left to write (tests, orderly shutdown).
  void wait_idle() noexcept;

  [[nodiscard]] DumpStats stats() const noexcept;

 private:
  struct Job {
    mf3::sync::FlightRecorder recorder;
    std::string reason;
  };
  struct Signature {
    std::size_t records = 0;
    mf3::core::Tick last_tick = 0;
    bool desync = false;
    friend bool operator==(const Signature&, const Signature&) = default;
  };

  static bool worth_writing(const mf3::sync::FlightRecorder& recorder) noexcept;
  static Signature signature_of(const mf3::sync::FlightRecorder& recorder) noexcept;
  void run() noexcept;
  // Caller holds write_mutex_.
  bool write_locked(const mf3::sync::FlightRecorder& recorder, std::string_view reason) noexcept;
  void say(const std::string& line) noexcept;

  IFileSink& sink_;
  std::uint32_t pid_;
  LogFn log_;

  mutable std::mutex mutex_;  // guards the job slot, worker state and stats
  std::condition_variable wake_;
  std::condition_variable idle_;
  std::optional<Job> job_;
  bool busy_ = false;
  bool stopping_ = false;
  bool started_ = false;
  std::thread worker_;
  DumpStats stats_;

  std::mutex write_mutex_;  // one write at a time; guards written_
  std::optional<Signature> written_;
};

}  // namespace mf3::bridge
