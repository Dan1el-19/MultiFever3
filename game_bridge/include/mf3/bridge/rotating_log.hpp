#pragma once

// Windows only: an append-only text file that is opened once and kept open, and
// that never grows beyond a limit: when the next block would pass it, the file
// becomes `<path>.1` (replacing an older one) and a new file is started. So at
// most about twice the limit is on the disk. Not thread safe: one writer per object. Several
// processes (two game instances) may append to the same file, each line in one write (D-52);
// each process rotates by its own count, so the limit is approximate with two writers.
// Nothing here allocates, so it can be used while the process shuts down.

#include <array>
#include <cstdint>
#include <string_view>

namespace mf3::bridge {

class RotatingLog {
 public:
  static constexpr std::size_t kMaxPath = 1024;

  RotatingLog() = default;
  ~RotatingLog();
  RotatingLog(const RotatingLog&) = delete;
  RotatingLog& operator=(const RotatingLog&) = delete;

  // Sets the file. An empty or over-long `path` leaves the log disabled.
  void configure(const wchar_t* path, std::uint64_t max_bytes) noexcept;

  // Appends `block` (lines ended by '\n'; a last line without one is ended here),
  // every line with `prefix` in front.
  void append(std::string_view prefix, std::string_view block) noexcept;

  [[nodiscard]] std::uint64_t size() const noexcept { return size_; }

 private:
  bool open() noexcept;
  void rotate() noexcept;
  void flush(const char* data, std::size_t size) noexcept;

  std::array<wchar_t, kMaxPath> path_{};
  std::array<wchar_t, kMaxPath + 3> previous_{};
  std::uint64_t max_bytes_ = 0;
  std::uint64_t size_ = 0;
  void* file_ = nullptr;  // HANDLE; null or INVALID_HANDLE_VALUE when closed
};

}  // namespace mf3::bridge
