#pragma once

// Production IPackageIndex of the mod synchronization core (core/modset/mod_sync.hpp): the packages
// installed on this machine with their content summaries, hashed on a worker thread so that the
// menu and the IPC route never block on disk (docs/MOD_SYNC.md, docs/research/mod_sync.md §8).
//
// Portable (std::filesystem + the ISha256 / IFileHasher ports), no game headers: tested on Linux.
// Nothing here has run in the game. Where the Mod Hub directory lives on a real install is
// [STAT] in docs/research/mod_sync.md (C:\Users\Public\mod.io\10640\mods\<id>\); the caller passes
// it as `modhub_dir`.
//
// Threading: lookup(), lookup_any(), refresh() and problems() may be called from any thread and
// never block on disk. pump() does the disk work (the directory scan and the hashing of one package
// per job) and must run on one worker thread; IndexWorker is that thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "mf3/bridge/mod_collect.hpp"
#include "mf3/core/modset/mod_sync.hpp"

namespace mf3::bridge {

// Result of a lookup by id alone (the route lobby.hashes carries no kind).
struct AnyLookup {
  mf3::core::PackageInfo info;
  // The id is installed more than once (for example in the user mods and in Mod Hub): which copy
  // the game uses depends on its own precedence, so no hash is reported and the caller must not
  // guess.
  bool ambiguous = false;
};

// Work done by the worker since the index was created (not reset by refresh()): the figures the
// acceptance measurement of a large save needs (time to hash 40-70 packages, docs/MOD_SYNC.md §8).
struct IndexStats {
  std::uint64_t scans = 0;
  std::int64_t scan_us = 0;
  std::uint64_t packages = 0;  // packages hashed successfully
  std::uint64_t failed = 0;    // packages whose files could not be read or summarized
  std::uint64_t bytes = 0;     // bytes of the hashed files of those packages
  std::int64_t hash_us = 0;    // wall time of hashing them (worker thread, no queueing)
};

// The Mod Hub directory below the Windows public folder: <public>/mod.io/10640/mods ([STAT]
// docs/research/mod_sync.md §8; 10640 is the game id on mod.io). Empty when `public_dir` is empty:
// the caller obtains the public folder from the system and must not guess a drive.
[[nodiscard]] std::filesystem::path modhub_mods_dir(const std::filesystem::path& public_dir);

class HashingPackageIndex final : public mf3::core::IPackageIndex {
 public:
  // `sha` and `hasher` must outlive the index.
  HashingPackageIndex(const mf3::core::ISha256& sha, const IFileHasher& hasher, ModRoots roots,
                      std::filesystem::path modhub_dir);

  // The packages are looked up by id in the roots that match the kind: MpSelf in the user mods,
  // BuiltIn in <game>/mods/release, ModHub in the Mod Hub directory, Dlc in <game>/dlcs, Local in
  // the user mods. Pending until the first scan and the hash of that package are done; Missing when
  // the package is not installed, installed more than once in that root, or its files cannot be
  // read.
  [[nodiscard]] mf3::core::PackageInfo lookup(std::string_view mod_id,
                                              mf3::core::ModKind kind) const override;

  // The same without a kind: every installed package with this id, any root.
  [[nodiscard]] AnyLookup lookup_any(std::string_view mod_id) const;

  // Forget the scan and every hash; the next pump() rescans. Call after a download, an update or a
  // refresh of the game's mod list.
  void refresh();

  // One unit of work: the scan when one is due, otherwise the hash of one queued package. Returns
  // true while more work may be left.
  bool pump();

  // Problems found so far (unreadable mod.json, a package whose files could not be hashed).
  [[nodiscard]] std::vector<std::string> problems() const;

  [[nodiscard]] IndexStats stats() const;

 private:
  struct Candidate {
    std::filesystem::path dir;
    std::string id;
    std::uint32_t revision = 0;
  };
  enum class Slot : std::uint8_t { Ready, Failed };
  struct Cached {
    Slot slot = Slot::Failed;
    mf3::core::PackageSummary summary;
  };

  [[nodiscard]] static bool matches(PackageSource source, mf3::core::ModKind kind) noexcept;
  [[nodiscard]] AnyLookup resolve(const std::vector<Candidate>& found) const;
  [[nodiscard]] std::vector<Candidate> candidates(std::string_view id, bool any,
                                                  mf3::core::ModKind kind) const;

  const mf3::core::ISha256& sha_;
  const IFileHasher& hasher_;
  ModRoots roots_;
  std::filesystem::path modhub_dir_;

  mutable std::mutex mutex_;
  bool dirty_ = true;             // a scan is due
  bool scanned_ = false;          // `installed_` is valid
  std::uint64_t generation_ = 0;  // bumped by refresh(); stale results are dropped
  Installed installed_;
  mutable std::map<std::string, Cached> cache_;  // key: package directory (generic UTF-8)
  mutable std::set<std::string> queued_;
  mutable std::vector<Candidate> queue_;
  std::vector<std::string> problems_;
  IndexStats stats_;
};

// Runs HashingPackageIndex::pump() on its own thread until destroyed.
class IndexWorker {
 public:
  explicit IndexWorker(HashingPackageIndex& index);
  IndexWorker(const IndexWorker&) = delete;
  IndexWorker& operator=(const IndexWorker&) = delete;
  IndexWorker(IndexWorker&&) = delete;
  IndexWorker& operator=(IndexWorker&&) = delete;
  ~IndexWorker();

 private:
  HashingPackageIndex& index_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

}  // namespace mf3::bridge
