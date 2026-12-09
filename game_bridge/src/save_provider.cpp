#include "mf3/bridge/save_provider.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace mf3::bridge {

FileOpenProbe probe_open_for_read(const std::filesystem::path& path) noexcept {
#ifdef _WIN32
  // Same sharing the C runtime uses for std::ifstream: a failure here is what the stream saw.
  const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return FileOpenProbe{.ok = false, .os_error = static_cast<std::uint32_t>(GetLastError())};
  }
  CloseHandle(h);
  return FileOpenProbe{.ok = true, .os_error = 0};
#else
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    return FileOpenProbe{.ok = false, .os_error = static_cast<std::uint32_t>(errno)};
  }
  static_cast<void>(std::fclose(f));
  return FileOpenProbe{.ok = true, .os_error = 0};
#endif
}

std::string describe_file(const std::filesystem::path& path) noexcept {
  try {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
      return "exists=0";
    }
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
      return "exists=1 size=?";
    }
    return "exists=1 size=" + std::to_string(static_cast<std::uint64_t>(size));
  } catch (...) {
    return "exists=?";
  }
}

std::string sanitize_log_detail(std::string_view text, std::size_t max_chars) noexcept {
  try {
    std::string out;
    out.reserve(std::min(text.size(), max_chars));
    for (const char ch : text) {
      if (out.size() >= max_chars) {
        break;
      }
      const auto u = static_cast<unsigned char>(ch);
      out.push_back((u <= 0x20 || u >= 0x7F) ? '_' : ch);
    }
    return out;
  } catch (...) {
    return {};
  }
}

namespace {

using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::ISaveReader;
using mf3::core::ISaveWriter;
using mf3::core::ISha256;
using mf3::core::ISha256Stream;
using mf3::core::Result;
using mf3::core::SaveMetadata;
using mf3::core::Tick;
using mf3::core::WorldNonce;

struct HashedFile {
  std::uint64_t size = 0;
  Hash256 sha256{};
};

std::optional<std::uint64_t> parse_u64(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto res = std::from_chars(begin, end, value, 10);
  if (res.ec != std::errc{} || res.ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<std::int64_t> parse_i64(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto res = std::from_chars(begin, end, value, 10);
  if (res.ec != std::errc{} || res.ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<WorldStateProof> parse_world_proof(std::string_view text) noexcept {
  const std::size_t sep1 = text.find(':');
  if (sep1 == std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t sep2 = text.find(':', sep1 + 1);
  if (sep2 == std::string_view::npos || text.find(':', sep2 + 1) != std::string_view::npos) {
    return std::nullopt;
  }
  const auto world_entity = parse_i64(text.substr(0, sep1));
  const auto update_count = parse_i64(text.substr(sep1 + 1, sep2 - sep1 - 1));
  const auto tick_count = parse_i64(text.substr(sep2 + 1));
  if (!world_entity || !update_count || !tick_count) {
    return std::nullopt;
  }
  return WorldStateProof{
      .world_entity = *world_entity,
      .update_count = *update_count,
      .tick_count = *tick_count,
  };
}

std::uint64_t mix_nonce(std::uint64_t x) noexcept {
  x += 0x9e3779b97f4a7c15ULL;
  x = (x ^ (x >> 30U)) * 0xbf58476d1ce4e5b9ULL;
  x = (x ^ (x >> 27U)) * 0x94d049bb133111ebULL;
  x ^= (x >> 31U);
  return x == 0 ? 1ULL : x;
}

void remove_quietly(const std::filesystem::path& path) noexcept {
  if (path.empty()) {
    return;
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
}

// Replaces `dst` with `src` in the same directory. Removes any stale `dst` first so
// std::filesystem::rename behaves uniformly on POSIX and Windows.
bool replace_file(const std::filesystem::path& src, const std::filesystem::path& dst) noexcept {
  std::error_code ec;
  std::filesystem::remove(dst, ec);
  ec.clear();
  std::filesystem::rename(src, dst, ec);
  return !ec;
}

// Why a hash job failed, for the log (docs/SAVE_PROVIDER.md "Diagnostyka").
struct HashDiag {
  std::string what;  // "file missing", "open failed", "size changed during read", ...
  std::uint32_t os_error = 0;
  bool has_sizes = false;
  std::uint64_t declared = 0;  // file size when hashing started
  std::uint64_t read = 0;      // bytes read before the failure
};

Result<HashedFile> hash_file_streaming(const ISha256& sha256, const std::filesystem::path& path,
                                       std::uint64_t max_bytes, const std::atomic<bool>& cancelled,
                                       HashDiag& diag) {
  std::error_code ec;
  const bool regular = std::filesystem::is_regular_file(path, ec);
  if (ec) {
    diag.what = "file missing";
    diag.os_error = static_cast<std::uint32_t>(ec.value());
    return fail(Errc::NotFound);
  }
  if (!regular) {
    diag.what = "not a regular file";
    return fail(Errc::NotFound);
  }
  const std::uintmax_t declared = std::filesystem::file_size(path, ec);
  if (ec) {
    diag.what = "file size unreadable";
    diag.os_error = static_cast<std::uint32_t>(ec.value());
    return fail(Errc::NotFound);
  }
  diag.has_sizes = true;
  diag.declared = static_cast<std::uint64_t>(declared);
  if (declared > max_bytes) {
    diag.what = "too large max=" + std::to_string(max_bytes);
    return fail(Errc::TooLarge);
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    diag.what = "open failed";
    diag.os_error = probe_open_for_read(path).os_error;
    return fail(Errc::NotFound);
  }
  auto stream = sha256.create_stream();
  if (stream == nullptr) {
    diag.what = "sha256 stream unavailable";
    return fail(Errc::BadValue);
  }
  std::vector<std::uint8_t> buf(GameSaveProvider::kHashChunkBytes);
  std::uint64_t total = 0;
  while (in) {
    if (cancelled.load(std::memory_order_acquire)) {
      return fail(Errc::Closed);
    }
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const auto got = static_cast<std::size_t>(in.gcount());
    if (got == 0) {
      break;
    }
    if (got > max_bytes - total) {
      diag.what = "grew past limit max=" + std::to_string(max_bytes);
      diag.read = total;
      return fail(Errc::TooLarge);
    }
    stream->update(std::span<const std::uint8_t>(buf.data(), got));
    total += got;
  }
  diag.read = total;
  if (cancelled.load(std::memory_order_acquire)) {
    return fail(Errc::Closed);
  }
  if (in.bad()) {
    diag.what = "read error";
    return fail(Errc::BadValue);
  }
  if (total != declared) {
    diag.what = "size changed during read";
    return fail(Errc::BadValue);
  }
  return HashedFile{.size = total, .sha256 = stream->finalize()};
}

}  // namespace

// ---- SnapshotFile ----------------------------------------------------------

struct GameSaveProvider::SnapshotFile {
  std::filesystem::path path;
  std::atomic<bool> delete_on_release{false};

  explicit SnapshotFile(std::filesystem::path p) : path(std::move(p)) {}
  SnapshotFile(const SnapshotFile&) = delete;
  SnapshotFile& operator=(const SnapshotFile&) = delete;
  SnapshotFile(SnapshotFile&&) = delete;
  SnapshotFile& operator=(SnapshotFile&&) = delete;

  ~SnapshotFile() noexcept {
    if (delete_on_release.load(std::memory_order_acquire)) {
      remove_quietly(path);
    }
  }
};

// ---- HashJob & HashWorker --------------------------------------------------

struct GameSaveProvider::HashJob {
  std::filesystem::path path;
  std::uint64_t max_bytes = 0;
  std::shared_ptr<SnapshotFile> keep_alive;
  std::atomic<bool> cancelled{false};
  std::atomic<bool> done{false};
  std::mutex result_mutex;
  Result<HashedFile> result = fail(Errc::NotFound);
  HashDiag diag;                // guarded by result_mutex, valid once `done`
  std::int64_t elapsed_ms = 0;  // guarded by result_mutex, valid once `done`
};

class GameSaveProvider::HashWorker {
 public:
  explicit HashWorker(const ISha256& sha256) noexcept : sha256_(sha256) {}
  HashWorker(const HashWorker&) = delete;
  HashWorker& operator=(const HashWorker&) = delete;
  HashWorker(HashWorker&&) = delete;
  HashWorker& operator=(HashWorker&&) = delete;
  ~HashWorker() { shutdown(); }

  [[nodiscard]] std::shared_ptr<HashJob> submit(std::filesystem::path path, std::uint64_t max_bytes,
                                                std::shared_ptr<SnapshotFile> keep_alive = {}) {
    auto job = std::make_shared<HashJob>();
    job->path = std::move(path);
    job->max_bytes = max_bytes;
    job->keep_alive = std::move(keep_alive);
    const std::lock_guard lock(mutex_);
    if (stopping_) {
      job->result = fail(Errc::Closed);
      job->done.store(true, std::memory_order_release);
      return job;
    }
    if (!started_) {
      started_ = true;
      worker_ = std::thread([this] { run(); });
    }
    queue_.push_back(job);
    cv_.notify_one();
    return job;
  }

  void shutdown() noexcept {
    {
      const std::lock_guard lock(mutex_);
      stopping_ = true;
      for (const auto& job : queue_) {
        job->cancelled.store(true, std::memory_order_release);
        const std::lock_guard rlock(job->result_mutex);
        job->result = fail(Errc::Closed);
        job->done.store(true, std::memory_order_release);
      }
      queue_.clear();
      if (current_ != nullptr) {
        current_->cancelled.store(true, std::memory_order_release);
      }
    }
    cv_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
  }

 private:
  void run() noexcept {
    for (;;) {
      std::shared_ptr<HashJob> job;
      {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
        if (stopping_) {
          return;
        }
        job = std::move(queue_.front());
        queue_.pop_front();
        current_ = job;
      }
      Result<HashedFile> res = fail(Errc::BadValue);
      HashDiag diag;
      const auto started = std::chrono::steady_clock::now();
      try {
        res = hash_file_streaming(sha256_, job->path, job->max_bytes, job->cancelled, diag);
      } catch (...) {
        res = fail(Errc::BadValue);
        diag.what = "exception";
      }
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - started)
                               .count();
      {
        const std::lock_guard rlock(job->result_mutex);
        job->result = res;
        job->diag = std::move(diag);
        job->elapsed_ms = static_cast<std::int64_t>(elapsed);
      }
      job->done.store(true, std::memory_order_release);
      {
        const std::lock_guard lock(mutex_);
        current_.reset();
      }
    }
  }

  const ISha256& sha256_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<std::shared_ptr<HashJob>> queue_;
  std::shared_ptr<HashJob> current_;
  std::thread worker_;
  bool started_ = false;
  bool stopping_ = false;
};

// ---- FileSaveReader --------------------------------------------------------

class GameSaveProvider::FileSaveReader final : public ISaveReader {
 public:
  FileSaveReader(std::shared_ptr<SnapshotFile> snapshot, std::uint64_t expected_bytes)
      : snapshot_(std::move(snapshot)),
        stream_(snapshot_->path, std::ios::binary),
        expected_bytes_(expected_bytes) {}

  [[nodiscard]] bool open_ok() const noexcept { return stream_.is_open(); }

  Result<std::size_t> read(std::span<std::uint8_t> dst) override {
    if (failed_ || !stream_.is_open()) {
      return fail(Errc::BadValue);
    }
    if (bytes_read_ >= expected_bytes_) {
      // Confirm no unexpected trailing data exists on disk.
      if (stream_.peek() != std::ifstream::traits_type::eof()) {
        failed_ = true;
        return fail(Errc::TooLarge);
      }
      return std::size_t{0};
    }
    if (dst.empty()) {
      return std::size_t{0};
    }
    const std::uint64_t remaining = expected_bytes_ - bytes_read_;
    const auto want = static_cast<std::size_t>(
        std::min<std::uint64_t>(remaining, static_cast<std::uint64_t>(dst.size())));
    stream_.read(reinterpret_cast<char*>(dst.data()), static_cast<std::streamsize>(want));
    const auto got = static_cast<std::size_t>(stream_.gcount());
    if (stream_.bad()) {
      failed_ = true;
      return fail(Errc::BadValue);
    }
    if (got == 0) {
      // Ended before expected_bytes_.
      failed_ = true;
      return fail(Errc::Truncated);
    }
    bytes_read_ += got;
    return got;
  }

 private:
  // Order matters on Windows: stream_ is destroyed BEFORE snapshot_, closing the file
  // handle before ~SnapshotFile() deletes the snapshot file.
  std::shared_ptr<SnapshotFile> snapshot_;
  std::ifstream stream_;
  std::uint64_t expected_bytes_ = 0;
  std::uint64_t bytes_read_ = 0;
  bool failed_ = false;
};

// ---- FileSaveWriter --------------------------------------------------------

class GameSaveProvider::FileSaveWriter final : public ISaveWriter {
 public:
  FileSaveWriter(std::uint64_t transfer_id, std::string save_name, std::filesystem::path tmp_path,
                 std::filesystem::path final_path, SaveMetadata expected_meta,
                 std::unique_ptr<ISha256Stream> sha_stream, IGameSaveDriver& driver,
                 std::shared_ptr<HashWorker> worker, std::uint64_t max_save_bytes,
                 std::function<void(WorldNonce)> on_world_nonce,
                 std::function<void(std::string_view)> log)
      : transfer_id_(transfer_id),
        save_name_(std::move(save_name)),
        tmp_path_(std::move(tmp_path)),
        final_path_(std::move(final_path)),
        expected_meta_(expected_meta),
        sha_stream_(std::move(sha_stream)),
        driver_(driver),
        worker_(std::move(worker)),
        max_save_bytes_(max_save_bytes),
        on_world_nonce_(std::move(on_world_nonce)),
        log_(std::move(log)),
        tmp_stream_(tmp_path_, std::ios::binary | std::ios::trunc) {}

  ~FileSaveWriter() override { cleanup(); }

  [[nodiscard]] bool open_ok() const noexcept {
    return tmp_stream_.is_open() && sha_stream_ != nullptr;
  }

  Result<void> write(std::span<const std::uint8_t> data) override {
    if (aborted_ || load_started_ || !tmp_stream_.is_open()) {
      return fail(Errc::OutOfOrder);
    }
    if (data.empty()) {
      return {};
    }
    if (data.size() > expected_meta_.uncompressed_bytes - bytes_written_) {
      return fail(Errc::TooLarge);
    }
    tmp_stream_.write(reinterpret_cast<const char*>(data.data()),
                      static_cast<std::streamsize>(data.size()));
    if (!tmp_stream_.good()) {
      return fail(Errc::BadValue);
    }
    sha_stream_->update(data);
    bytes_written_ += data.size();
    return {};
  }

  Result<void> begin_load(const SaveMetadata& meta, WorldNonce new_nonce) override {
    if (aborted_ || load_started_) {
      return fail(Errc::OutOfOrder);
    }
    const auto prepare_started = std::chrono::steady_clock::now();
    tmp_stream_.flush();
    const bool ok = tmp_stream_.good();
    tmp_stream_.close();
    if (!ok || bytes_written_ != meta.uncompressed_bytes) {
      abort();
      return fail(Errc::BadValue);
    }
    const Hash256 computed = sha_stream_->finalize();
    if (computed != meta.save_sha256) {
      abort();
      return fail(Errc::BadValue);
    }
    if (!replace_file(tmp_path_, final_path_)) {
      abort();
      return fail(Errc::BadValue);
    }
    // Apply the new session nonce before the game reloads the world (docs/SAVE_PROVIDER.md §2.3).
    if (on_world_nonce_) {
      on_world_nonce_(new_nonce);
    }
    const LoadRequest req{
        .transfer_id = transfer_id_,
        .save_name = save_name_,
        .save_path = final_path_,
        .meta = meta,
        .new_nonce = new_nonce,
        .is_host = false,
    };
    if (const auto res = driver_.start_load(req); !res) {
      abort();
      return fail(res.error());
    }
    load_meta_ = meta;
    load_started_ = true;
    load_started_at_ = std::chrono::steady_clock::now();
    prepare_ms_ = ms_between(prepare_started, load_started_at_);
    return {};
  }

  Result<std::optional<Hash256>> poll_load() override {
    if (aborted_ || !load_started_) {
      return fail(Errc::OutOfOrder);
    }
    if (verify_job_ == nullptr) {
      const auto state = driver_.poll_load(transfer_id_);
      if (!state) {
        return fail(state.error());
      }
      if (*state == GameOpState::Pending) {
        return std::optional<Hash256>{std::nullopt};
      }
      if (*state == GameOpState::Failed) {
        return fail(Errc::BadValue);
      }
      verify_job_ = worker_->submit(final_path_, max_save_bytes_);
      game_done_at_ = std::chrono::steady_clock::now();
    }
    if (!verify_job_->done.load(std::memory_order_acquire)) {
      return std::optional<Hash256>{std::nullopt};
    }
    const std::lock_guard rlock(verify_job_->result_mutex);
    if (!verify_job_->result) {
      return fail(verify_job_->result.error());
    }
    if (verify_job_->result->size != load_meta_.uncompressed_bytes) {
      return fail(Errc::BadValue);
    }
    if (!load_logged_) {
      load_logged_ = true;
      say("resync provider: client load done tid=" + std::to_string(transfer_id_) +
          " prepare_ms=" + std::to_string(prepare_ms_) + " game_load_ms=" +
          std::to_string(ms_between(load_started_at_, game_done_at_)) +
          " verify_hash_ms=" + std::to_string(verify_job_->elapsed_ms) +
          " since_begin_ms=" + std::to_string(ms_between(load_started_at_,
                                                          std::chrono::steady_clock::now())));
    }
    return std::optional<Hash256>{verify_job_->result->sha256};
  }

  void abort() noexcept override {
    aborted_ = true;
    cleanup();
  }

 private:
  using Clock = std::chrono::steady_clock;

  static std::int64_t ms_between(Clock::time_point from, Clock::time_point to) noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count();
  }

  void say(std::string_view line) const noexcept {
    try {
      if (log_) {
        log_(line);
      }
    } catch (...) {  // NOLINT(bugprone-empty-catch): logging never fails a resync
    }
  }

  void cleanup() noexcept {
    if (tmp_stream_.is_open()) {
      tmp_stream_.close();
    }
    if (verify_job_ != nullptr) {
      verify_job_->cancelled.store(true, std::memory_order_release);
      verify_job_.reset();
    }
    if (load_started_) {
      driver_.cancel_load(transfer_id_);
    }
    remove_quietly(tmp_path_);
    remove_quietly(final_path_);
  }

  std::uint64_t transfer_id_ = 0;
  std::string save_name_;
  std::filesystem::path tmp_path_;
  std::filesystem::path final_path_;
  SaveMetadata expected_meta_;
  SaveMetadata load_meta_;
  std::unique_ptr<ISha256Stream> sha_stream_;
  IGameSaveDriver& driver_;
  std::shared_ptr<HashWorker> worker_;
  std::uint64_t max_save_bytes_ = 0;
  std::function<void(WorldNonce)> on_world_nonce_;
  std::function<void(std::string_view)> log_;
  Clock::time_point load_started_at_;
  Clock::time_point game_done_at_;
  std::int64_t prepare_ms_ = 0;
  bool load_logged_ = false;
  std::ofstream tmp_stream_;
  std::uint64_t bytes_written_ = 0;
  std::shared_ptr<HashJob> verify_job_;
  bool load_started_ = false;
  bool aborted_ = false;
};

// ---- GameSaveProvider ------------------------------------------------------

GameSaveProvider::GameSaveProvider(const ISha256& sha256, IGameSaveDriver& driver,
                                   SaveProviderConfig config)
    : sha256_(sha256),
      driver_(driver),
      cfg_(std::move(config)),
      worker_(std::make_shared<HashWorker>(sha256)) {}

GameSaveProvider::~GameSaveProvider() {
  worker_->shutdown();
  std::map<std::uint64_t, CaptureEntry> leftover;
  {
    const std::lock_guard lock(mutex_);
    leftover.swap(captures_);
  }
  for (auto& [tid, entry] : leftover) {
    driver_.cancel_save(tid);
    driver_.cancel_load(tid);
    if (entry.hash_job != nullptr) {
      entry.hash_job->cancelled.store(true, std::memory_order_release);
    }
    if (entry.host_verify_job != nullptr) {
      entry.host_verify_job->cancelled.store(true, std::memory_order_release);
    }
    if (entry.snapshot != nullptr) {
      entry.snapshot->delete_on_release.store(true, std::memory_order_release);
    }
  }
}

void GameSaveProvider::say(std::string_view line) const noexcept {
  try {
    if (cfg_.log) {
      cfg_.log(line);
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch): logging never fails a resync
  }
}

const char* GameSaveProvider::stage_name(CaptureStage stage) noexcept {
  switch (stage) {
    case CaptureStage::Saving:
      return "saving";
    case CaptureStage::Hashing:
      return "hashing";
    case CaptureStage::Ready:
      return "ready";
    case CaptureStage::HostLoading:
      return "host_loading";
    case CaptureStage::HostVerifying:
      return "host_verifying";
    case CaptureStage::Failed:
      return "failed";
  }
  return "unknown";
}

namespace {

std::string file_name_of(const std::filesystem::path& path) noexcept {
  try {
    return path.filename().string();
  } catch (...) {
    return "?";
  }
}

std::string errc_token(Errc err) {
  std::string text(mf3::core::to_string(err));
  std::replace(text.begin(), text.end(), ' ', '_');
  return text;
}

}  // namespace

// One line per failure: "resync provider: <op> FAILED tid=<tid> stage=<stage> err=<errc>
// [detail=..] [path=<file name>] [size=<declared>/<read>] [win32=<code>]". Never throws.
void GameSaveProvider::log_failure(std::string_view op, std::uint64_t transfer_id,
                                   std::string_view stage, Errc err,
                                   const ResyncFailNote& note) const noexcept {
  try {
    std::string line = "resync provider: ";
    line.append(op);
    line += " FAILED tid=" + std::to_string(transfer_id);
    line += " stage=";
    line.append(stage);
    line += " err=" + errc_token(err);
    if (!note.detail.empty()) {
      line += " detail=" + sanitize_log_detail(note.detail);
    }
    if (!note.path.empty()) {
      line += " path=" + sanitize_log_detail(note.path);
    }
    if (note.has_size) {
      line += " size=" + std::to_string(note.declared) + "/" + std::to_string(note.read);
    }
    if (note.os_error) {
      line += " win32=" + std::to_string(*note.os_error);
    }
    say(line);
  } catch (...) {  // NOLINT(bugprone-empty-catch): logging never fails a resync
  }
}

bool GameSaveProvider::has_active_game_op_locked() const noexcept {
  for (const auto& [tid, entry] : captures_) {
    static_cast<void>(tid);
    if (entry.stage == CaptureStage::Saving || entry.stage == CaptureStage::HostLoading) {
      return true;
    }
  }
  return false;
}

namespace {

// "<what>" or "<what>:<driver detail>" (the game side's text, e.g. Lua's `err`).
std::string with_driver_detail(std::string_view what, const std::string& driver_detail) {
  std::string out(what);
  if (!driver_detail.empty()) {
    out += ":" + driver_detail;
  }
  return out;
}

}  // namespace

Result<void> GameSaveProvider::begin_capture(std::uint64_t transfer_id, Tick suggested_tick,
                                             WorldNonce new_nonce) {
  if (transfer_id == 0 || cfg_.save_dir.empty()) {
    log_failure("begin_capture", transfer_id, "none", Errc::BadValue, {"bad_args"});
    return fail(Errc::BadValue);
  }
  const std::string stem = mf3::core::format_resync_save_stem(cfg_.process_id, transfer_id);
  if (!mf3::core::is_valid_save_stem(stem)) {
    log_failure("begin_capture", transfer_id, "none", Errc::BadValue, {"bad_stem"});
    return fail(Errc::BadValue);
  }

  const Tick start_tick =
      cfg_.resolve_start_tick ? cfg_.resolve_start_tick(suggested_tick) : suggested_tick;
  const std::filesystem::path save_path = cfg_.save_dir / (stem + ".sav");

  {
    const std::lock_guard lock(mutex_);
    if (captures_.contains(transfer_id)) {
      log_failure("begin_capture", transfer_id, "none", Errc::OutOfOrder, {"duplicate_tid"});
      return fail(Errc::OutOfOrder);
    }
    if (has_active_game_op_locked()) {
      log_failure("begin_capture", transfer_id, "none", Errc::OutOfOrder, {"busy"});
      return fail(Errc::OutOfOrder);
    }
    std::error_code ec;
    std::filesystem::create_directories(cfg_.save_dir, ec);
    if (ec) {
      log_failure("begin_capture", transfer_id, "none", Errc::BadValue,
                  {"create_dir_failed", "", static_cast<std::uint32_t>(ec.value())});
      return fail(Errc::BadValue);
    }
    remove_quietly(save_path);

    CaptureEntry entry;
    entry.transfer_id = transfer_id;
    entry.start_tick = start_tick;
    entry.new_nonce = new_nonce;
    entry.save_name = stem;
    entry.snapshot = std::make_shared<SnapshotFile>(save_path);
    entry.stage = CaptureStage::Saving;
    entry.op_started = std::chrono::steady_clock::now();
    captures_.emplace(transfer_id, std::move(entry));
  }

  const SaveRequest req{
      .transfer_id = transfer_id,
      .save_name = stem,
      .save_path = save_path,
      .suggested_tick = start_tick,
      .new_nonce = new_nonce,
  };
  if (const auto res = driver_.start_save(req); !res) {
    log_failure("begin_capture", transfer_id, "saving", res.error(),
                {with_driver_detail("start_save", driver_.last_error_detail(transfer_id)),
                 file_name_of(save_path)});
    release_snapshot(transfer_id);
    return fail(res.error());
  }
  say("resync provider: save requested tid=" + std::to_string(transfer_id) + " name=" + stem +
      " start_tick=" + std::to_string(start_tick));
  return {};
}

Result<std::optional<SaveMetadata>> GameSaveProvider::poll_capture(std::uint64_t transfer_id) {
  CaptureStage stage = CaptureStage::Failed;
  std::shared_ptr<SnapshotFile> snapshot;
  std::shared_ptr<HashJob> hash_job;
  SaveMetadata ready_meta;
  Errc failed_err = Errc::BadValue;
  std::chrono::steady_clock::time_point op_started{};

  {
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      log_failure("poll_capture", transfer_id, "none", Errc::NotFound, {"unknown_tid"});
      return fail(Errc::NotFound);
    }
    op_started = it->second.op_started;
    stage = it->second.stage;
    snapshot = it->second.snapshot;
    hash_job = it->second.hash_job;
    ready_meta = it->second.meta;
    failed_err = it->second.failure;
  }

  if (stage == CaptureStage::Ready) {
    return std::optional<SaveMetadata>{ready_meta};
  }
  if (stage == CaptureStage::Failed) {
    return fail(failed_err);  // already logged when the capture failed
  }

  const auto mark_failed = [&](Errc err) {
    const std::lock_guard lock(mutex_);
    if (const auto it = captures_.find(transfer_id); it != captures_.end()) {
      it->second.stage = CaptureStage::Failed;
      it->second.failure = err;
      it->second.failed = true;
    }
  };

  if (stage == CaptureStage::Saving) {
    const auto op = driver_.poll_save(transfer_id);
    if (!op) {
      log_failure("poll_capture", transfer_id, "saving", op.error(),
                  {with_driver_detail("poll_save", driver_.last_error_detail(transfer_id)),
                   file_name_of(snapshot->path)});
      mark_failed(op.error());
      return fail(op.error());
    }
    if (*op == GameOpState::Pending) {
      return std::optional<SaveMetadata>{std::nullopt};
    }
    if (*op == GameOpState::Failed) {
      std::string detail = driver_.last_error_detail(transfer_id);
      if (detail.empty()) {
        detail = "lua_reported_failure";
      }
      log_failure("poll_capture", transfer_id, "saving", Errc::BadValue,
                  {std::move(detail), file_name_of(snapshot->path)});
      mark_failed(Errc::BadValue);
      return fail(Errc::BadValue);
    }

    const std::string file_state = describe_file(snapshot->path);
    say("resync provider: save reported ok by Lua tid=" + std::to_string(transfer_id) + " " +
        file_state + " game_save_ms=" +
        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - op_started)
                           .count()));
    auto job = worker_->submit(snapshot->path, cfg_.max_save_bytes, snapshot);
    say("resync provider: hash started tid=" + std::to_string(transfer_id) + " " + file_state);
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      job->cancelled.store(true, std::memory_order_release);
      return fail(Errc::NotFound);
    }
    it->second.hash_job = std::move(job);
    it->second.stage = CaptureStage::Hashing;
    return std::optional<SaveMetadata>{std::nullopt};
  }

  if (stage == CaptureStage::Hashing) {
    if (hash_job == nullptr) {
      log_failure("poll_capture", transfer_id, "hashing", Errc::BadValue, {"no_hash_job"});
      mark_failed(Errc::BadValue);
      return fail(Errc::BadValue);
    }
    if (!hash_job->done.load(std::memory_order_acquire)) {
      return std::optional<SaveMetadata>{std::nullopt};
    }
    Result<HashedFile> hashed = fail(Errc::BadValue);
    HashDiag diag;
    std::int64_t elapsed_ms = 0;
    {
      const std::lock_guard rlock(hash_job->result_mutex);
      hashed = hash_job->result;
      diag = hash_job->diag;
      elapsed_ms = hash_job->elapsed_ms;
    }
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      return fail(Errc::NotFound);
    }
    if (!hashed) {
      ResyncFailNote note(diag.what, file_name_of(snapshot->path));
      if (diag.has_sizes) {
        note.with_size(diag.declared, diag.read);
      }
      if (diag.os_error != 0) {
        note.os_error = diag.os_error;
      }
      log_failure("poll_capture", transfer_id, "hashing", hashed.error(), note);
      it->second.stage = CaptureStage::Failed;
      it->second.failure = hashed.error();
      it->second.failed = true;
      return fail(hashed.error());
    }
    it->second.meta = SaveMetadata{
        .start_tick = it->second.start_tick,
        .uncompressed_bytes = hashed->size,
        .save_sha256 = hashed->sha256,
    };
    it->second.stage = CaptureStage::Ready;
    say("resync provider: hash done tid=" + std::to_string(transfer_id) +
        " size=" + std::to_string(hashed->size) + " ms=" + std::to_string(elapsed_ms));
    return std::optional<SaveMetadata>{it->second.meta};
  }

  log_failure("poll_capture", transfer_id, stage_name(stage), Errc::OutOfOrder, {"bad_stage"});
  return fail(Errc::OutOfOrder);
}

Result<void> GameSaveProvider::begin_host_load(std::uint64_t transfer_id, const SaveMetadata& meta,
                                               WorldNonce new_nonce) {
  const auto saved_world = driver_.saved_world_state(transfer_id);
  LoadRequest req;
  {
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      log_failure("begin_host_load", transfer_id, "none", Errc::NotFound, {"unknown_tid"});
      return fail(Errc::NotFound);
    }
    const CaptureStage stage = it->second.stage;
    const char* why = nullptr;
    if (stage != CaptureStage::Ready) {
      why = "bad_stage";
    } else if (it->second.meta != meta) {
      why = "meta_mismatch";
    } else if (has_active_game_op_locked()) {
      why = "busy";
    }
    if (why != nullptr) {
      log_failure("begin_host_load", transfer_id, stage_name(stage), Errc::OutOfOrder, {why});
      return fail(Errc::OutOfOrder);
    }
    it->second.stage = CaptureStage::HostLoading;
    it->second.op_started = std::chrono::steady_clock::now();
    it->second.load_meta = meta;
    it->second.host_verify_job.reset();
    it->second.verify_logged = false;
    req = LoadRequest{
        .transfer_id = transfer_id,
        .save_name = it->second.save_name,
        .save_path = it->second.snapshot->path,
        .meta = meta,
        .new_nonce = new_nonce,
        .is_host = true,
        .expected_update_count =
            saved_world ? std::optional<std::int64_t>{saved_world->update_count} : std::nullopt,
    };
  }

  // Apply the new session nonce before the host reloads its own world (B1 / SAVE_PROVIDER.md).
  if (cfg_.on_world_nonce) {
    cfg_.on_world_nonce(new_nonce);
  }
  if (const auto res = driver_.start_load(req); !res) {
    log_failure("begin_host_load", transfer_id, "host_loading", res.error(),
                {with_driver_detail("start_load", driver_.last_error_detail(transfer_id)),
                 file_name_of(req.save_path)});
    const std::lock_guard lock(mutex_);
    if (const auto it = captures_.find(transfer_id); it != captures_.end()) {
      if (res.error() == Errc::OutOfOrder) {
        it->second.stage = CaptureStage::Ready;
      } else {
        it->second.stage = CaptureStage::Failed;
        it->second.failure = res.error();
        it->second.failed = true;
      }
    }
    return fail(res.error());
  }
  say("resync: host loading captured save " + req.save_name);
  return {};
}

Result<std::optional<Hash256>> GameSaveProvider::poll_host_load(std::uint64_t transfer_id,
                                                                const SaveMetadata& meta) {
  CaptureStage stage = CaptureStage::Failed;
  std::shared_ptr<SnapshotFile> snapshot;
  std::shared_ptr<HashJob> verify_job;
  Errc failed_err = Errc::BadValue;
  std::chrono::steady_clock::time_point op_started{};

  {
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      log_failure("poll_host_load", transfer_id, "none", Errc::NotFound, {"unknown_tid"});
      return fail(Errc::NotFound);
    }
    op_started = it->second.op_started;
    if (it->second.load_meta != meta) {
      log_failure("poll_host_load", transfer_id, stage_name(it->second.stage), Errc::BadValue,
                  {"meta_mismatch"});
      return fail(Errc::BadValue);
    }
    stage = it->second.stage;
    snapshot = it->second.snapshot;
    verify_job = it->second.host_verify_job;
    failed_err = it->second.failure;
  }

  if (stage == CaptureStage::Failed) {
    return fail(failed_err);  // already logged when the load failed
  }

  const auto mark_failed = [&](Errc err) {
    const std::lock_guard lock(mutex_);
    if (const auto it = captures_.find(transfer_id); it != captures_.end()) {
      it->second.stage = CaptureStage::Failed;
      it->second.failure = err;
      it->second.failed = true;
    }
  };

  if (stage == CaptureStage::HostLoading) {
    const auto op = driver_.poll_load(transfer_id);
    if (!op) {
      log_failure("poll_host_load", transfer_id, "host_loading", op.error(),
                  {with_driver_detail("poll_load", driver_.last_error_detail(transfer_id)),
                   file_name_of(snapshot->path)});
      mark_failed(op.error());
      return fail(op.error());
    }
    if (*op == GameOpState::Pending) {
      return std::optional<Hash256>{std::nullopt};
    }
    if (*op == GameOpState::Failed) {
      std::string detail = driver_.last_error_detail(transfer_id);
      if (detail.empty()) {
        detail = "lua_reported_failure";
      }
      log_failure("poll_host_load", transfer_id, "host_loading", Errc::BadValue,
                  {std::move(detail), file_name_of(snapshot->path)});
      mark_failed(Errc::BadValue);
      return fail(Errc::BadValue);
    }

    const std::string file_state = describe_file(snapshot->path);
    say("resync provider: host load reported ok by Lua tid=" + std::to_string(transfer_id) + " " +
        file_state + " game_load_ms=" +
        std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - op_started)
                           .count()));
    auto job = worker_->submit(snapshot->path, cfg_.max_save_bytes, snapshot);
    say("resync provider: host verify hash started tid=" + std::to_string(transfer_id) + " " +
        file_state);
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      job->cancelled.store(true, std::memory_order_release);
      return fail(Errc::NotFound);
    }
    it->second.host_verify_job = std::move(job);
    it->second.stage = CaptureStage::HostVerifying;
    return std::optional<Hash256>{std::nullopt};
  }

  if (stage == CaptureStage::HostVerifying) {
    if (verify_job == nullptr) {
      log_failure("poll_host_load", transfer_id, "host_verifying", Errc::BadValue, {"no_hash_job"});
      mark_failed(Errc::BadValue);
      return fail(Errc::BadValue);
    }
    if (!verify_job->done.load(std::memory_order_acquire)) {
      return std::optional<Hash256>{std::nullopt};
    }
    Result<HashedFile> hashed = fail(Errc::BadValue);
    HashDiag diag;
    std::int64_t elapsed_ms = 0;
    {
      const std::lock_guard rlock(verify_job->result_mutex);
      hashed = verify_job->result;
      diag = verify_job->diag;
      elapsed_ms = verify_job->elapsed_ms;
    }
    if (!hashed) {
      ResyncFailNote note(diag.what, file_name_of(snapshot->path));
      if (diag.has_sizes) {
        note.with_size(diag.declared, diag.read);
      }
      if (diag.os_error != 0) {
        note.os_error = diag.os_error;
      }
      log_failure("poll_host_load", transfer_id, "host_verifying", hashed.error(), note);
      mark_failed(hashed.error());
      return fail(hashed.error());
    }
    if (hashed->size != meta.uncompressed_bytes) {
      log_failure("poll_host_load", transfer_id, "host_verifying", Errc::BadValue,
                  ResyncFailNote("size_mismatch", file_name_of(snapshot->path))
                      .with_size(meta.uncompressed_bytes, hashed->size));
      return fail(Errc::BadValue);
    }
    bool first_time = false;
    {
      const std::lock_guard lock(mutex_);
      if (const auto it = captures_.find(transfer_id); it != captures_.end()) {
        first_time = !it->second.verify_logged;
        it->second.verify_logged = true;
      }
    }
    if (first_time) {
      say("resync provider: host verify hash done tid=" + std::to_string(transfer_id) +
          " size=" + std::to_string(hashed->size) + " ms=" + std::to_string(elapsed_ms));
    }
    return std::optional<Hash256>{hashed->sha256};
  }

  log_failure("poll_host_load", transfer_id, stage_name(stage), Errc::OutOfOrder, {"bad_stage"});
  return fail(Errc::OutOfOrder);
}

Result<std::unique_ptr<ISaveReader>> GameSaveProvider::open_reader(std::uint64_t transfer_id) {
  std::shared_ptr<SnapshotFile> snapshot;
  std::uint64_t expected_bytes = 0;
  {
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      log_failure("open_reader", transfer_id, "none", Errc::NotFound, {"unknown_tid"});
      return fail(Errc::NotFound);
    }
    if (it->second.stage != CaptureStage::Ready) {
      log_failure("open_reader", transfer_id, stage_name(it->second.stage), Errc::OutOfOrder,
                  {"bad_stage"});
      return fail(Errc::OutOfOrder);
    }
    snapshot = it->second.snapshot;
    expected_bytes = it->second.meta.uncompressed_bytes;
  }

  const std::filesystem::path path = snapshot->path;
  auto reader = std::make_unique<FileSaveReader>(std::move(snapshot), expected_bytes);
  if (!reader->open_ok()) {
    log_failure("open_reader", transfer_id, "ready", Errc::NotFound,
                {"open_failed", file_name_of(path), probe_open_for_read(path).os_error});
    return fail(Errc::NotFound);
  }
  return std::unique_ptr<ISaveReader>(std::move(reader));
}

void GameSaveProvider::release_snapshot(std::uint64_t transfer_id) noexcept {
  std::optional<CaptureEntry> removed;
  {
    const std::lock_guard lock(mutex_);
    const auto it = captures_.find(transfer_id);
    if (it == captures_.end()) {
      return;
    }
    removed.emplace(std::move(it->second));
    captures_.erase(it);
  }
  driver_.cancel_save(transfer_id);
  driver_.cancel_load(transfer_id);
  if (removed->hash_job != nullptr) {
    removed->hash_job->cancelled.store(true, std::memory_order_release);
  }
  if (removed->host_verify_job != nullptr) {
    removed->host_verify_job->cancelled.store(true, std::memory_order_release);
  }
  if (removed->snapshot != nullptr) {
    // resync_debug: keep the file unless the attempt finished successfully (host load verified).
    const bool completed = removed->stage == CaptureStage::HostVerifying && removed->verify_logged;
    if (cfg_.keep_snapshot_on_failure && !completed) {
      say("resync provider: kept snapshot tid=" + std::to_string(transfer_id) +
          " stage=" + stage_name(removed->stage) + " path=" +
          sanitize_log_detail(file_name_of(removed->snapshot->path)) + " (resync_debug)");
    } else {
      removed->snapshot->delete_on_release.store(true, std::memory_order_release);
    }
  }
}

Result<std::unique_ptr<ISaveWriter>> GameSaveProvider::begin_receive(
    std::uint64_t transfer_id, const SaveMetadata& expected_meta, WorldNonce /*new_nonce*/) {
  if (transfer_id == 0 || cfg_.save_dir.empty()) {
    return fail(Errc::BadValue);
  }
  if (expected_meta.uncompressed_bytes > cfg_.max_save_bytes) {
    return fail(Errc::TooLarge);
  }
  std::error_code ec;
  std::filesystem::create_directories(cfg_.save_dir, ec);
  if (ec) {
    return fail(Errc::BadValue);
  }

  const std::string stem = mf3::core::format_resync_save_stem(cfg_.process_id, transfer_id);
  if (!mf3::core::is_valid_save_stem(stem)) {
    return fail(Errc::BadValue);
  }
  const std::filesystem::path tmp_path = cfg_.save_dir / (stem + ".sav.tmp");
  const std::filesystem::path final_path = cfg_.save_dir / (stem + ".sav");
  auto sha_stream = sha256_.create_stream();
  if (sha_stream == nullptr) {
    return fail(Errc::BadValue);
  }

  auto writer = std::make_unique<FileSaveWriter>(transfer_id, stem, tmp_path, final_path,
                                                 expected_meta, std::move(sha_stream), driver_,
                                                 worker_, cfg_.max_save_bytes, cfg_.on_world_nonce, cfg_.log);
  if (!writer->open_ok()) {
    return fail(Errc::BadValue);
  }
  return std::unique_ptr<ISaveWriter>(std::move(writer));
}

std::size_t GameSaveProvider::active_snapshot_count() const noexcept {
  const std::lock_guard lock(mutex_);
  return captures_.size();
}

// ---- SaveBridgeChannel -----------------------------------------------------

SaveBridgeChannel::SaveBridgeChannel(SaveBridgeChannelConfig config) : cfg_(std::move(config)) {}

bool SaveBridgeChannel::has_pending_op_locked() const noexcept {
  return (active_save_ && active_save_->state == GameOpState::Pending) ||
         (active_load_ && active_load_->state == GameOpState::Pending);
}

std::uint64_t SaveBridgeChannel::issue_load_nonce_locked(std::uint64_t transfer_id) noexcept {
  const std::uint64_t seq = next_load_nonce_seq_++;
  const std::uint64_t seed = seq ^ (transfer_id << 32U) ^ (lua_generation_ << 16U) ^ 0x4d463352ULL;
  return mix_nonce(seed);
}

Result<void> SaveBridgeChannel::start_save(const SaveRequest& req) {
  if (req.transfer_id == 0 || !mf3::core::is_valid_save_stem(req.save_name)) {
    return fail(Errc::BadValue);
  }
  const std::lock_guard lock(mutex_);
  if (has_pending_op_locked()) {
    return fail(Errc::OutOfOrder);
  }
  active_save_ = PendingSave{
      .transfer_id = req.transfer_id,
      .save_name = req.save_name,
      .dispatched = false,
      .state = GameOpState::Pending,
  };
  ++stats_.saves_started;
  last_error_detail_.clear();
  last_error_tid_ = 0;
  return {};
}

Result<GameOpState> SaveBridgeChannel::poll_save(std::uint64_t transfer_id) {
  const std::lock_guard lock(mutex_);
  if (!active_save_ || active_save_->transfer_id != transfer_id) {
    return fail(Errc::NotFound);
  }
  return active_save_->state;
}

void SaveBridgeChannel::cancel_save(std::uint64_t transfer_id) noexcept {
  const std::lock_guard lock(mutex_);
  if (active_save_ && active_save_->transfer_id == transfer_id) {
    if (active_save_->dispatched && active_save_->state == GameOpState::Pending) {
      pending_cancel_ = transfer_id;
    }
    active_save_.reset();
  }
}

Result<void> SaveBridgeChannel::start_load(const LoadRequest& req) {
  if (req.transfer_id == 0 || !mf3::core::is_valid_save_stem(req.save_name) ||
      req.max_update_count_ahead < 0) {
    return fail(Errc::BadValue);
  }
  const std::lock_guard lock(mutex_);
  if (has_pending_op_locked()) {
    return fail(Errc::OutOfOrder);
  }
  const std::uint64_t nonce = issue_load_nonce_locked(req.transfer_id);
  active_load_ = PendingLoad{
      .transfer_id = req.transfer_id,
      .save_name = req.save_name,
      .is_host = req.is_host,
      .load_nonce = nonce,
      .dispatched = false,
      .load_invoked = false,
      .dispatch_gen = 0,
      .expected_update_count = req.expected_update_count,
      .max_update_count_ahead = req.max_update_count_ahead,
      .state = GameOpState::Pending,
  };
  ++stats_.loads_started;
  last_error_detail_.clear();
  last_error_tid_ = 0;
  return {};
}

Result<GameOpState> SaveBridgeChannel::poll_load(std::uint64_t transfer_id) {
  const std::lock_guard lock(mutex_);
  if (!active_load_ || active_load_->transfer_id != transfer_id) {
    return fail(Errc::NotFound);
  }
  return active_load_->state;
}

void SaveBridgeChannel::cancel_load(std::uint64_t transfer_id) noexcept {
  const std::lock_guard lock(mutex_);
  if (active_load_ && active_load_->transfer_id == transfer_id) {
    if (active_load_->dispatched && active_load_->state == GameOpState::Pending) {
      pending_cancel_ = transfer_id;
    }
    active_load_.reset();
  }
}

std::optional<WorldStateProof> SaveBridgeChannel::saved_world_state(
    std::uint64_t transfer_id) const noexcept {
  const std::lock_guard lock(mutex_);
  if (last_saved_world_ && last_saved_world_->first == transfer_id) {
    return last_saved_world_->second;
  }
  return std::nullopt;
}

void SaveBridgeChannel::set_control_handlers(ResyncControlHandlers handlers) noexcept {
  const std::lock_guard lock(control_mutex_);
  control_handlers_ = std::move(handlers);
}

// Waits for a handler that is running right now: the handlers capture the runtime, which is
// destroyed after this returns.
void SaveBridgeChannel::clear_control_handlers() noexcept {
  const std::lock_guard lock(control_mutex_);
  control_handlers_ = {};
}

std::optional<WorldStateProof> SaveBridgeChannel::last_loaded_world_state() const noexcept {
  const std::lock_guard lock(mutex_);
  return last_loaded_world_;
}

std::string SaveBridgeChannel::handle_ipc(std::string_view body) noexcept {
  try {
    // Sample engine-side GameTime.updateCount outside mutex_ when confirming a load.
    std::optional<std::int64_t> engine_update_count;
    if (body.starts_with("resync.loaded:") && cfg_.read_engine_update_count) {
      engine_update_count = cfg_.read_engine_update_count();
    }

    if (body == "resync.trigger" || body.starts_with("resync.trigger:")) {
      std::string_view reason = "manual";
      if (body.size() > 14) {
        reason = body.substr(15);
        if (reason.empty() || reason.size() > 64) {
          return "ERR:bad_reason";
        }
        for (const unsigned char ch : reason) {
          if (ch < 0x20 || ch > 0x7E) {
            return "ERR:bad_reason";
          }
        }
      }
      // The handler runs under control_mutex_ (not mutex_): see clear_control_handlers().
      const std::lock_guard lock(control_mutex_);
      if (!control_handlers_.on_trigger) {
        return "ERR:no_sync_runtime";
      }
      return control_handlers_.on_trigger(reason);
    }

    if (body == "resync.status") {
      const std::lock_guard lock(control_mutex_);
      if (!control_handlers_.on_status) {
        if (cfg_.read_fail_closed_reason) {
          if (const auto blocked = cfg_.read_fail_closed_reason()) {
            return "ERR:fail_closed:" + *blocked;
          }
        }
        return "ERR:no_sync_runtime";
      }
      return "OK:" + control_handlers_.on_status();
    }

    if (body == "resync.force_desync") {
      const std::lock_guard lock(control_mutex_);
      if (!control_handlers_.on_force_desync) {
        return "ERR:no_sync_runtime";
      }
      return control_handlers_.on_force_desync();
    }

    const std::lock_guard lock(mutex_);
    if (body == "resync.hello") {
      ++lua_generation_;
      ++stats_.lua_hellos;
      // Never mark LOAD Succeeded on a bare resync.hello! When an invoked load is pending on an
      // earlier C++-issued generation, issue a confirmation challenge with the C++ load_nonce;
      // Lua must reply with resync.loaded carrying live world state.
      if (active_load_ && active_load_->load_invoked &&
          active_load_->state == GameOpState::Pending &&
          lua_generation_ > active_load_->dispatch_gen) {
        return "OK:" + std::to_string(lua_generation_) +
               ":CONFIRM:" + std::to_string(active_load_->transfer_id) + ":" +
               std::to_string(active_load_->load_nonce) + ":" + active_load_->save_name;
      }
      return "OK:" + std::to_string(lua_generation_);
    }

    if (body.starts_with("resync.poll:")) {
      const auto parsed = parse_u64(body.substr(12));
      if (!parsed) {
        return "ERR:bad_gen";
      }
      if (lua_generation_ == 0 || *parsed != lua_generation_) {
        return "ERR:stale_gen";
      }
      ++stats_.lua_polls;
      if (pending_cancel_) {
        const std::uint64_t tid = *pending_cancel_;
        pending_cancel_.reset();
        return "CANCEL:" + std::to_string(tid);
      }
      if (active_save_ && !active_save_->dispatched &&
          active_save_->state == GameOpState::Pending) {
        active_save_->dispatched = true;
        return "SAVE:" + std::to_string(active_save_->transfer_id) + ":" + active_save_->save_name;
      }
      if (active_load_ && !active_load_->dispatched &&
          active_load_->state == GameOpState::Pending) {
        active_load_->dispatched = true;
        active_load_->dispatch_gen = lua_generation_;
        active_load_->load_invoked = false;
        return "LOAD:" + std::to_string(active_load_->transfer_id) + ":" + active_load_->save_name +
               ":" + (active_load_->is_host ? "host" : "client") + ":" +
               std::to_string(active_load_->load_nonce);
      }
      return "NONE";
    }

    if (body == "resync.poll") {
      return "ERR:missing_gen";
    }

    if (body.starts_with("resync.load_begin:")) {
      // Format: resync.load_begin:<tid>:<load_nonce>:<gen>
      const std::string_view rest = body.substr(18);
      const std::size_t sep1 = rest.find(':');
      if (sep1 == std::string_view::npos) {
        return "ERR:bad_load_begin";
      }
      const std::size_t sep2 = rest.find(':', sep1 + 1);
      if (sep2 == std::string_view::npos || rest.find(':', sep2 + 1) != std::string_view::npos) {
        return "ERR:bad_load_begin";
      }
      const auto tid = parse_u64(rest.substr(0, sep1));
      const auto nonce = parse_u64(rest.substr(sep1 + 1, sep2 - sep1 - 1));
      const auto gen = parse_u64(rest.substr(sep2 + 1));
      if (!tid || !nonce || !gen) {
        return "ERR:bad_load_begin";
      }
      if (!active_load_ || active_load_->transfer_id != *tid || !active_load_->dispatched ||
          active_load_->state != GameOpState::Pending) {
        return "ERR:stale_load";
      }
      if (*nonce != active_load_->load_nonce) {
        return "ERR:bad_nonce";
      }
      if (*gen != active_load_->dispatch_gen || *gen != lua_generation_) {
        return "ERR:stale_gen";
      }
      active_load_->load_invoked = true;
      return "OK";
    }

    if (body.starts_with("resync.loaded:")) {
      // Format: resync.loaded:<tid>:<load_nonce>:<gen>:<world_entity>:<update_count>:<tick_count>
      std::string_view rest = body.substr(14);
      const auto next_field = [&rest]() -> std::optional<std::string_view> {
        const std::size_t pos = rest.find(':');
        if (pos == std::string_view::npos) {
          return std::nullopt;
        }
        const std::string_view field = rest.substr(0, pos);
        rest.remove_prefix(pos + 1);
        return field;
      };
      const auto tid_str = next_field();
      const auto nonce_str = next_field();
      const auto gen_str = next_field();
      if (!tid_str || !nonce_str || !gen_str || rest.empty()) {
        return "ERR:bad_loaded";
      }
      const auto tid = parse_u64(*tid_str);
      const auto nonce = parse_u64(*nonce_str);
      const auto gen = parse_u64(*gen_str);
      const auto proof = parse_world_proof(rest);
      if (!tid || !nonce || !gen) {
        return "ERR:bad_loaded";
      }
      if (!proof) {
        return "ERR:bad_world";
      }
      if (!active_load_ || active_load_->transfer_id != *tid ||
          active_load_->state != GameOpState::Pending) {
        return "ERR:stale_load";
      }
      if (!active_load_->load_invoked) {
        return "ERR:not_invoked";
      }
      if (*nonce != active_load_->load_nonce) {
        return "ERR:bad_nonce";
      }
      if (*gen != lua_generation_ || *gen <= active_load_->dispatch_gen) {
        return "ERR:stale_gen";
      }
      if (!proof->valid()) {
        return "ERR:no_world";
      }
      if (active_load_->expected_update_count.has_value()) {
        const std::int64_t expected = *active_load_->expected_update_count;
        if (proof->update_count < expected ||
            proof->update_count - expected > active_load_->max_update_count_ahead) {
          active_load_->state = GameOpState::Failed;
          ++stats_.loads_failed;
          // No spaces: mf3_auto.ps1 reads detail= as one token.
          last_error_detail_ = "world_mismatch:expected=" + std::to_string(expected) +
                               ":got=" + std::to_string(proof->update_count) +
                               ":max=" + std::to_string(active_load_->max_update_count_ahead);
          last_error_tid_ = active_load_->transfer_id;
          return "ERR:world_mismatch";
        }
      }
      if (engine_update_count.has_value()) {
        const std::int64_t diff = *engine_update_count >= proof->update_count
                                      ? *engine_update_count - proof->update_count
                                      : proof->update_count - *engine_update_count;
        if (diff > active_load_->max_update_count_ahead) {
          active_load_->state = GameOpState::Failed;
          ++stats_.loads_failed;
          last_error_detail_ =
              "engine_world_mismatch:engine=" + std::to_string(*engine_update_count) +
              ":got=" + std::to_string(proof->update_count) +
              ":max=" + std::to_string(active_load_->max_update_count_ahead);
          last_error_tid_ = active_load_->transfer_id;
          return "ERR:engine_world_mismatch";
        }
      }
      last_loaded_world_ = *proof;
      active_load_->state = GameOpState::Succeeded;
      ++stats_.loads_succeeded;
      return "OK";
    }

    if (body.starts_with("resync.done:")) {
      // Format:
      //   resync.done:<tid>:save:ok[:<world_entity>:<update_count>:<tick_count>]
      //   resync.done:<tid>:<save|load>:err[:<detail>]
      std::string_view rest = body.substr(12);
      const auto next_field = [&rest]() -> std::optional<std::string_view> {
        const std::size_t pos = rest.find(':');
        if (pos == std::string_view::npos) {
          return std::nullopt;
        }
        const std::string_view field = rest.substr(0, pos);
        rest.remove_prefix(pos + 1);
        return field;
      };
      const auto tid_str = next_field();
      const auto op_str = next_field();
      if (!tid_str || !op_str || rest.empty()) {
        return "ERR:bad_done";
      }
      const auto tid = parse_u64(*tid_str);
      if (!tid) {
        return "ERR:bad_tid";
      }
      std::string_view status_str = rest;
      std::string_view detail;
      if (const std::size_t sep = rest.find(':'); sep != std::string_view::npos) {
        status_str = rest.substr(0, sep);
        detail = rest.substr(sep + 1);
      }
      const bool ok = (status_str == "ok");
      const bool err = (status_str == "err");
      if (!ok && !err) {
        return "ERR:bad_status";
      }
      if (*op_str == "save") {
        if (!active_save_ || active_save_->transfer_id != *tid) {
          return "ERR:stale_save";
        }
        if (active_save_->state == GameOpState::Pending) {
          if (ok) {
            if (!detail.empty()) {
              const auto proof = parse_world_proof(detail);
              if (proof && proof->valid()) {
                last_saved_world_ = std::make_pair(*tid, *proof);
              }
            }
            active_save_->state = GameOpState::Succeeded;
            ++stats_.saves_succeeded;
          } else {
            active_save_->state = GameOpState::Failed;
            ++stats_.saves_failed;
            last_error_detail_.assign(detail);
            last_error_tid_ = *tid;
          }
        }
        return "OK";
      }
      if (*op_str == "load") {
        if (ok) {
          // Load success MUST be confirmed via resync.loaded with C++ load_nonce and world state.
          return "ERR:use_resync_loaded";
        }
        if (!active_load_ || active_load_->transfer_id != *tid) {
          return "ERR:stale_load";
        }
        if (active_load_->state == GameOpState::Pending) {
          active_load_->state = GameOpState::Failed;
          ++stats_.loads_failed;
          last_error_detail_.assign(detail);
          last_error_tid_ = *tid;
        }
        return "OK";
      }
      return "ERR:bad_op";
    }

    return "ERR:unknown_cmd";
  } catch (...) {
    return "ERR:exception";
  }
}

SaveBridgeStats SaveBridgeChannel::stats() const noexcept {
  const std::lock_guard lock(mutex_);
  return stats_;
}

std::uint64_t SaveBridgeChannel::lua_generation() const noexcept {
  const std::lock_guard lock(mutex_);
  return lua_generation_;
}

std::string SaveBridgeChannel::last_error_detail(std::uint64_t transfer_id) const {
  const std::lock_guard lock(mutex_);
  return last_error_tid_ == transfer_id ? last_error_detail_ : std::string();
}

std::string SaveBridgeChannel::last_error_detail() const {
  const std::lock_guard lock(mutex_);
  return last_error_detail_;
}

}  // namespace mf3::bridge
