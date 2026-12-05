#include "mf3/bridge/rotating_log.hpp"

#include <windows.h>

#include <algorithm>
#include <cwchar>

namespace mf3::bridge {

RotatingLog::~RotatingLog() {
  // The handle is shared for reading and deleting, but a still open file keeps its directory from
  // being removed on filesystems with legacy delete semantics (libstdc++ remove_all on Windows).
  if (file_ != nullptr && file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
}

void RotatingLog::configure(const wchar_t* path, std::uint64_t max_bytes) noexcept {
  path_.fill(L'\0');
  previous_.fill(L'\0');
  const std::size_t length = path == nullptr ? 0 : std::wcslen(path);
  if (length == 0 || length >= kMaxPath) return;
  std::copy_n(path, length, path_.begin());
  std::copy_n(path, length, previous_.begin());
  previous_[length] = L'.';
  previous_[length + 1] = L'1';
  max_bytes_ = max_bytes;
}

bool RotatingLog::open() noexcept {
  if (path_.front() == L'\0') return false;
  if (file_ != nullptr && file_ != INVALID_HANDLE_VALUE) return true;
  // FILE_SHARE_WRITE: a second game instance appends to the same file (D-52). FILE_APPEND_DATA
  // makes every WriteFile an atomic append at the current end, so whole lines stay whole as
  // long as each line goes out in one WriteFile (see append).
  file_ = CreateFileW(path_.data(), FILE_APPEND_DATA,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file_ == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  size_ = GetFileSizeEx(file_, &size) != FALSE ? static_cast<std::uint64_t>(size.QuadPart) : 0;
  return true;
}

void RotatingLog::rotate() noexcept {
  if (file_ != nullptr && file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
  file_ = nullptr;
  MoveFileExW(path_.data(), previous_.data(), MOVEFILE_REPLACE_EXISTING);
  size_ = 0;
}

void RotatingLog::flush(const char* data, std::size_t size) noexcept {
  DWORD written = 0;
  WriteFile(file_, data, static_cast<DWORD>(size), &written, nullptr);
}

void RotatingLog::append(std::string_view prefix, std::string_view block) noexcept {
  if (block.empty() || !open()) return;
  const auto newlines = static_cast<std::uint64_t>(std::ranges::count(block, '\n'));
  const std::uint64_t lines = newlines + (block.back() == '\n' ? 0 : 1);
  const std::uint64_t bytes = block.size() + prefix.size() * lines + (block.back() == '\n' ? 0 : 1);
  if (max_bytes_ != 0 && size_ != 0 && size_ + bytes > max_bytes_) {
    rotate();
    if (!open()) return;
  }
  // One WriteFile per line (prefix + text + end), so that two processes appending to the same
  // file never split each other's lines. A line longer than the buffer goes out in pieces.
  std::array<char, 1024> buffer{};
  while (!block.empty()) {
    const auto end = block.find('\n');
    const bool terminated = end != std::string_view::npos;
    const auto line = block.substr(0, terminated ? end + 1 : block.size());
    std::size_t used = 0;
    const auto put = [&](std::string_view part) {
      while (!part.empty()) {
        if (used == buffer.size()) {
          flush(buffer.data(), used);
          used = 0;
        }
        const std::size_t count = std::min(part.size(), buffer.size() - used);
        std::copy_n(part.data(), count, buffer.data() + used);
        used += count;
        part.remove_prefix(count);
      }
    };
    put(prefix);
    put(line);
    if (!terminated) put("\n");
    flush(buffer.data(), used);
    block.remove_prefix(line.size());
  }
  size_ += bytes;
}

}  // namespace mf3::bridge
