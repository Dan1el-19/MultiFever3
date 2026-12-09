#include "mf3/bridge/package_index.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace mf3::bridge {

namespace {

namespace fs = std::filesystem;
using mf3::core::ModKind;
using mf3::core::PackageInfo;
using mf3::core::PackageLookup;

std::string key_of(const fs::path& dir) {
  std::string out;
  for (const char8_t c : dir.generic_u8string()) {
    out.push_back(static_cast<char>(c));
  }
  return out;
}

}  // namespace

HashingPackageIndex::HashingPackageIndex(const mf3::core::ISha256& sha, const IFileHasher& hasher,
                                         ModRoots roots, fs::path modhub_dir)
    : sha_(sha), hasher_(hasher), roots_(std::move(roots)), modhub_dir_(std::move(modhub_dir)) {}

bool HashingPackageIndex::matches(PackageSource source, ModKind kind) noexcept {
  switch (kind) {
    case ModKind::MpSelf:
    case ModKind::Local:
      return source == PackageSource::User;
    case ModKind::BuiltIn:
      return source == PackageSource::BuiltIn;
    case ModKind::ModHub:
      return source == PackageSource::ModHub;
    case ModKind::Dlc:
      return source == PackageSource::Dlc;
  }
  return false;
}

std::vector<HashingPackageIndex::Candidate> HashingPackageIndex::candidates(std::string_view id,
                                                                            bool any,
                                                                            ModKind kind) const {
  std::vector<Candidate> out;
  for (const InstalledPackage& p : installed_.packages) {
    if (p.mod_id == id && (any || matches(p.source, kind))) {
      out.push_back(Candidate{p.dir, p.mod_id, p.revision});
    }
  }
  return out;
}

AnyLookup HashingPackageIndex::resolve(const std::vector<Candidate>& found) const {
  AnyLookup out;
  if (found.empty()) {
    out.info.status = PackageLookup::Missing;
    return out;
  }
  if (found.size() > 1) {
    out.info.status = PackageLookup::Missing;
    out.ambiguous = true;
    return out;
  }
  const Candidate& c = found.front();
  const std::string key = key_of(c.dir);
  const auto hit = cache_.find(key);
  if (hit != cache_.end()) {
    if (hit->second.slot == Slot::Ready) {
      out.info.status = PackageLookup::Ready;
      out.info.summary = hit->second.summary;
    } else {
      out.info.status = PackageLookup::Missing;
    }
    return out;
  }
  if (queued_.insert(key).second) {
    queue_.push_back(c);
  }
  out.info.status = PackageLookup::Pending;
  return out;
}

PackageInfo HashingPackageIndex::lookup(std::string_view mod_id, ModKind kind) const {
  const std::lock_guard lock(mutex_);
  if (!scanned_) {
    PackageInfo pending;
    pending.status = PackageLookup::Pending;
    return pending;
  }
  return resolve(candidates(mod_id, false, kind)).info;
}

AnyLookup HashingPackageIndex::lookup_any(std::string_view mod_id) const {
  const std::lock_guard lock(mutex_);
  if (!scanned_) {
    AnyLookup pending;
    pending.info.status = PackageLookup::Pending;
    return pending;
  }
  return resolve(candidates(mod_id, true, ModKind::ModHub));
}

void HashingPackageIndex::refresh() {
  const std::lock_guard lock(mutex_);
  dirty_ = true;
  scanned_ = false;  // lookups answer Pending until the rescan is done
  ++generation_;
}

std::vector<std::string> HashingPackageIndex::problems() const {
  const std::lock_guard lock(mutex_);
  return problems_;
}

IndexStats HashingPackageIndex::stats() const {
  const std::lock_guard lock(mutex_);
  return stats_;
}

std::filesystem::path modhub_mods_dir(const std::filesystem::path& public_dir) {
  if (public_dir.empty()) {
    return {};
  }
  return public_dir / "mod.io" / "10640" / "mods";
}

bool HashingPackageIndex::pump() {
  std::uint64_t generation = 0;
  bool scan = false;
  Candidate job;
  {
    const std::lock_guard lock(mutex_);
    generation = generation_;
    if (dirty_) {
      dirty_ = false;
      scan = true;
    } else if (!queue_.empty()) {
      job = std::move(queue_.back());  // newest first: the lookups the menu asked for last
      queue_.pop_back();
    } else {
      return false;
    }
  }

  if (scan) {
    const auto started = std::chrono::steady_clock::now();
    Installed found = discover_installed(roots_, modhub_dir_);
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started);
    const std::lock_guard lock(mutex_);
    ++stats_.scans;
    stats_.scan_us += elapsed.count();
    if (generation == generation_) {
      installed_ = std::move(found);
      problems_ = installed_.problems;
      cache_.clear();
      queued_.clear();
      queue_.clear();
      scanned_ = true;
    } else {
      dirty_ = true;  // refreshed while scanning: this result is stale
    }
    return true;
  }

  const auto hash_started = std::chrono::steady_clock::now();
  Cached result;
  mf3::core::PackageEntry entry;
  std::string problem;
  std::uint64_t hashed_bytes = 0;
  if (auto files = hash_package_files(job.dir, hasher_)) {
    entry.id = job.id;
    entry.revision = job.revision;
    entry.files = std::move(*files);
    for (const auto& f : entry.files) {
      hashed_bytes += f.size;
    }
    if (auto summary = mf3::core::summarize_package(sha_, entry)) {
      result.slot = Slot::Ready;
      result.summary = *summary;
    } else {
      problem = "cannot summarize: " + job.id;
    }
  } else {
    problem = "cannot hash files of: " + job.id;
  }

  const auto hash_elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - hash_started);
  const std::lock_guard lock(mutex_);
  if (result.slot == Slot::Ready) {
    ++stats_.packages;
    stats_.bytes += hashed_bytes;
  } else {
    ++stats_.failed;
  }
  stats_.hash_us += hash_elapsed.count();
  if (generation == generation_) {
    cache_[key_of(job.dir)] = result;
    if (!problem.empty()) {
      problems_.push_back(std::move(problem));
    }
  }
  return true;
}

IndexWorker::IndexWorker(HashingPackageIndex& index) : index_(index) {
  thread_ = std::thread([this] {
    while (!stop_.load(std::memory_order_acquire)) {
      if (!index_.pump()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
  });
}

IndexWorker::~IndexWorker() {
  stop_.store(true, std::memory_order_release);
  if (thread_.joinable()) {
    thread_.join();
  }
}

}  // namespace mf3::bridge
