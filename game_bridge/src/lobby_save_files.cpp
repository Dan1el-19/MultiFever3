#include "mf3/bridge/lobby_save_files.hpp"

#include <array>
#include <fstream>
#include <ios>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>

#include "mf3/bridge/menu_lobby_service.hpp"

namespace mf3::bridge {

namespace {

using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::Result;

constexpr std::string_view kPartSuffix = ".mf3part";
constexpr int kMaxNameAttempts = 100;

class FileSaveReader final : public mf3::core::ISaveReader {
 public:
  explicit FileSaveReader(std::ifstream in) : in_(std::move(in)) {}

  Result<std::size_t> read(std::span<std::uint8_t> dst) override {
    if (dst.empty()) {
      return std::size_t{0};
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): byte buffer for iostream
    in_.read(reinterpret_cast<char*>(dst.data()), static_cast<std::streamsize>(dst.size()));
    const std::streamsize got = in_.gcount();
    if (in_.bad()) {
      return fail(Errc::BadValue);
    }
    return static_cast<std::size_t>(got);
  }

 private:
  std::ifstream in_;
};

// `<stem>.sav`, `<stem> (mf3).sav`, `<stem> (mf3 2).sav`, ...
std::string candidate_name(const std::string& stem, int attempt) {
  if (attempt == 0) {
    return stem;
  }
  if (attempt == 1) {
    return stem + " (mf3)";
  }
  return stem + " (mf3 " + std::to_string(attempt) + ")";
}

std::string save_stem(std::string name) {
  constexpr std::string_view kExt = ".sav";
  if (name.size() > kExt.size() &&
      name.compare(name.size() - kExt.size(), kExt.size(), kExt) == 0) {
    name.resize(name.size() - kExt.size());
  }
  return name;
}

class FolderLobbySaveFile final : public mf3::core::ILobbySaveFile {
 public:
  FolderLobbySaveFile(std::filesystem::path dir, std::string stem, std::filesystem::path part,
                      std::ofstream out, std::optional<std::string>* saved_name)
      : dir_(std::move(dir)),
        stem_(std::move(stem)),
        part_(std::move(part)),
        out_(std::move(out)),
        saved_name_(saved_name) {}
  FolderLobbySaveFile(const FolderLobbySaveFile&) = delete;
  FolderLobbySaveFile& operator=(const FolderLobbySaveFile&) = delete;
  FolderLobbySaveFile(FolderLobbySaveFile&&) = delete;
  FolderLobbySaveFile& operator=(FolderLobbySaveFile&&) = delete;
  ~FolderLobbySaveFile() override { abort(); }

  Result<void> write(std::span<const std::uint8_t> data) override {
    if (!open_) {
      return fail(Errc::OutOfOrder);
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): byte buffer for iostream
    out_.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    if (!out_) {
      return fail(Errc::BadValue);
    }
    return {};
  }

  Result<void> commit() override {
    if (!open_) {
      return fail(Errc::OutOfOrder);
    }
    out_.flush();
    const bool written = static_cast<bool>(out_);
    out_.close();
    if (!written || out_.fail()) {
      abort();
      return fail(Errc::BadValue);
    }
    for (int attempt = 0; attempt < kMaxNameAttempts; ++attempt) {
      const std::string name = candidate_name(stem_, attempt);
      const std::filesystem::path target = dir_ / std::filesystem::path(name + ".sav");
      std::error_code ec;
      if (std::filesystem::exists(target, ec) || ec) {
        continue;  // never replace a save
      }
      std::filesystem::rename(part_, target, ec);
      if (ec) {
        abort();
        return fail(Errc::BadValue);
      }
      open_ = false;
      *saved_name_ = name;
      return {};
    }
    abort();
    return fail(Errc::BadValue);
  }

  void abort() noexcept override {
    if (!open_) {
      return;
    }
    open_ = false;
    try {
      out_.close();
    } catch (...) {  // NOLINT(bugprone-empty-catch): best effort, the file is removed next
    }
    std::error_code ec;
    std::filesystem::remove(part_, ec);
  }

 private:
  std::filesystem::path dir_;
  std::string stem_;
  std::filesystem::path part_;
  std::ofstream out_;
  std::optional<std::string>* saved_name_;
  bool open_ = true;
};

}  // namespace

FileLobbySaveSource::FileLobbySaveSource(std::filesystem::path file, const Hash256& save_sha256)
    : file_(std::move(file)), sha256_(save_sha256) {}

Result<mf3::core::LobbySaveSourceFile> FileLobbySaveSource::open(const Hash256& save_sha256) {
  if (save_sha256 != sha256_ || file_.empty()) {
    return fail(Errc::NotFound);
  }
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(file_, ec);
  if (ec) {
    return fail(Errc::NotFound);
  }
  std::ifstream in(file_, std::ios::binary);
  if (!in) {
    return fail(Errc::NotFound);
  }
  return mf3::core::LobbySaveSourceFile{.reader = std::make_unique<FileSaveReader>(std::move(in)),
                                        .uncompressed_bytes = static_cast<std::uint64_t>(size)};
}

FolderLobbySaveSink::FolderLobbySaveSink(std::filesystem::path save_dir)
    : dir_(std::move(save_dir)) {}

void FolderLobbySaveSink::set_save_name(std::string name) { name_ = std::move(name); }

Result<std::unique_ptr<mf3::core::ILobbySaveFile>> FolderLobbySaveSink::begin(
    const Hash256& /*save_sha256*/, std::uint64_t /*uncompressed_bytes*/) {
  const auto file = menu_save_file(dir_, name_);  // refuses separators, "..", control chars
  if (!file) {
    return fail(Errc::BadValue);
  }
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);
  if (ec) {
    return fail(Errc::BadValue);
  }
  std::filesystem::path part = *file;
  part += std::string(kPartSuffix);
  std::ofstream out(part, std::ios::binary | std::ios::trunc);
  if (!out) {
    return fail(Errc::BadValue);
  }
  return std::unique_ptr<mf3::core::ILobbySaveFile>(std::make_unique<FolderLobbySaveFile>(
      dir_, save_stem(name_), std::move(part), std::move(out), &saved_name_));
}

}  // namespace mf3::bridge
