#pragma once

// Shared fixtures of the mod-sync tests: a fake SHA-256, a map-backed IPackageIndex (host side) and
// helpers that derive a LocalInventory from the same packages (join side).

#include <map>
#include <memory>
#include <string>
#include <utility>

#include "../support/buffered_sha256_stream.hpp"
#include "mf3/core/modset/mod_sync.hpp"

namespace mf3::test {

inline mf3::core::Hash256 filled(std::uint8_t v) {
  mf3::core::Hash256 h{};
  h.fill(v);
  return h;
}

// Not a real hash: folds the input into 32 bytes. Enough to check what is hashed.
class FakeSha final : public mf3::core::ISha256 {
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

inline mf3::core::PackageEntry package(std::string id, std::uint32_t rev, std::uint8_t seed) {
  mf3::core::PackageEntry p;
  p.id = std::move(id);
  p.revision = rev;
  p.files.push_back({"mod.json", 100U + seed, filled(seed)});
  p.files.push_back(
      {"content/mod.script.lua", 200U + seed, filled(static_cast<std::uint8_t>(seed + 1))});
  return p;
}

// What the host's disk looks like: id to package (any kind), plus a per-id pending/missing switch.
class MapIndex final : public mf3::core::IPackageIndex {
 public:
  void add(const mf3::core::PackageEntry& p) { packages_[p.id] = p; }
  void remove(const std::string& id) { packages_.erase(id); }
  void set_pending(const std::string& id, bool pending) {
    if (pending) {
      pending_.insert({id, true});
    } else {
      pending_.erase(id);
    }
  }

  [[nodiscard]] mf3::core::PackageInfo lookup(std::string_view mod_id,
                                              mf3::core::ModKind kind) const override {
    const std::string id(mod_id);
    mf3::core::PackageInfo out;
    const auto it = packages_.find(id);
    if (it == packages_.end()) {
      out.status = mf3::core::PackageLookup::Missing;
      return out;
    }
    if (pending_.contains(id)) {
      out.status = mf3::core::PackageLookup::Pending;
      return out;
    }
    out.status = mf3::core::PackageLookup::Ready;
    if (kind == mf3::core::ModKind::Dlc) {
      out.summary.revision = it->second.revision;  // a DLC is never hashed
      return out;
    }
    const FakeSha sha;
    const auto summary = mf3::core::summarize_package(sha, it->second);
    out.summary = *summary;
    return out;
  }

 private:
  std::map<std::string, mf3::core::PackageEntry> packages_;
  std::map<std::string, bool> pending_;
};

}  // namespace mf3::test
