#pragma once

// Shared by the package index and the menu mod sync tests: a fake SHA-256, a temporary directory
// and an install layout with the roots of build 40444 (game/, user/, modhub/).

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "../support/buffered_sha256_stream.hpp"
#include "mf3/bridge/mod_collect.hpp"
#include "mf3/core/hash.hpp"

namespace mf3::test {

// Not a real hash: folds the input into 32 bytes. Enough to tell inputs apart.
class FoldSha final : public mf3::core::ISha256 {
 public:
  [[nodiscard]] mf3::core::Hash256 compute(std::span<const std::uint8_t> data) const override {
    mf3::core::Hash256 h{};
    for (std::size_t i = 0; i < data.size(); ++i) {
      h[i % h.size()] = static_cast<std::uint8_t>(h[i % h.size()] * 31U + data[i] + 1U);
    }
    return h;
  }
  [[nodiscard]] std::unique_ptr<mf3::core::ISha256Stream> create_stream() const override {
    return std::make_unique<BufferedSha256Stream>(*this);
  }
};

class PackageDir {
 public:
  PackageDir() {
    static std::atomic<unsigned> counter{0};
    path_ = std::filesystem::temp_directory_path() /
            ("mf3_pkgindex_test_" + std::to_string(counter++) + "_" +
             std::to_string(static_cast<unsigned long long>(
                 std::filesystem::file_time_type::clock::now().time_since_epoch().count())));
    std::filesystem::create_directories(path_);
  }
  PackageDir(const PackageDir&) = delete;
  PackageDir& operator=(const PackageDir&) = delete;
  ~PackageDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

  void write(const std::string& rel, const std::string& content) const {
    const std::filesystem::path p = path_ / rel;
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << content;
  }

  [[nodiscard]] mf3::bridge::ModRoots roots() const {
    mf3::bridge::ModRoots r;
    r.game_dir = path_ / "game";
    r.user_dir = path_ / "user";
    return r;
  }
  [[nodiscard]] std::filesystem::path modhub() const { return path_ / "modhub"; }

  // A package under `root` ("game/mods/release", "user/mods", "modhub", "game/dlcs").
  void package(const std::string& root, const std::string& folder, const std::string& id,
               const std::string& lua, int revision = 1) const {
    write(root + "/" + folder + "/mod.json",
          R"({"modId":")" + id + R"(","revision":)" + std::to_string(revision) + "}");
    write(root + "/" + folder + "/content/mod.script.lua", lua);
  }

 private:
  std::filesystem::path path_;
};

}  // namespace mf3::test
