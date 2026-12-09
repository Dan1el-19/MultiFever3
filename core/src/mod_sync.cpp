#include "mf3/core/modset/mod_sync.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {

namespace {

constexpr std::array<std::uint8_t, 8> kPackageMagic = {'M', 'F', '3', 'P', 'K', 'G', 'H', 0};
constexpr std::array<std::uint8_t, 8> kMpSelfMagic = {'M', 'F', '3', 'M', 'P', 'S', 'L', 'F'};
constexpr std::uint32_t kPackageFormat = 1;
constexpr std::size_t kMaxIdBytes = 255;

bool zero(const Hash256& h) noexcept {
  return std::ranges::all_of(h, [](std::uint8_t b) { return b == 0; });
}

bool valid_id(std::string_view id) noexcept { return !id.empty() && id.size() <= kMaxIdBytes; }

template <class T, class Proj>
bool strictly_ascending(const std::vector<T>& v, Proj proj) {
  return std::ranges::adjacent_find(
             v, [&](const T& a, const T& b) { return !(proj(a) < proj(b)); }) == v.end();
}

}  // namespace

std::string_view to_string(SyncError e) noexcept {
  switch (e) {
    case SyncError::ProtocolMismatch:
      return "PROTOCOL_MISMATCH";
    case SyncError::MpModMismatch:
      return "MP_MOD_MISMATCH";
    case SyncError::MissingDlc:
      return "MISSING_DLC";
    case SyncError::MissingBuiltIn:
      return "MISSING_BUILTIN";
    case SyncError::StagingOverride:
      return "STAGING_OVERRIDE";
    case SyncError::HashMismatch:
      return "HASH_MISMATCH";
    case SyncError::HostOutdatedMod:
      return "HOST_OUTDATED_MOD";
    case SyncError::LocalUnsupported:
      return "LOCAL_UNSUPPORTED";
    case SyncError::HostUnsupportedLocalMod:
      return "HOST_UNSUPPORTED_LOCAL_MOD";
    case SyncError::HostModMissing:
      return "HOST_MOD_MISSING";
    case SyncError::ManifestInvalid:
      return "MANIFEST_INVALID";
    case SyncError::ModhubNotLoggedIn:
      return "MODHUB_NOT_LOGGED_IN";
    case SyncError::ModhubUnavailable:
      return "MODHUB_UNAVAILABLE";
    case SyncError::InsufficientSpace:
      return "INSUFFICIENT_SPACE";
    case SyncError::RestartRequired:
      return "RESTART_REQUIRED";
  }
  return "UNKNOWN";
}

std::string_view to_string(ModKind k) noexcept {
  switch (k) {
    case ModKind::MpSelf:
      return "mp_self";
    case ModKind::BuiltIn:
      return "builtin";
    case ModKind::ModHub:
      return "modhub";
    case ModKind::Local:
      return "local";
    case ModKind::Dlc:
      return "dlc";
  }
  return "unknown";
}

std::string_view to_string(EntryState s) noexcept {
  switch (s) {
    case EntryState::Match:
      return "MATCH";
    case EntryState::Pending:
      return "PENDING";
    case EntryState::DlcOk:
      return "DLC_OK";
    case EntryState::MissingDlc:
      return "MISSING_DLC";
    case EntryState::MissingModHub:
      return "MISSING_MODHUB";
    case EntryState::MissingBuiltIn:
      return "MISSING_BUILTIN";
    case EntryState::MpModMismatch:
      return "MP_MOD_MISMATCH";
    case EntryState::StagingOverride:
      return "STAGING_OVERRIDE";
    case EntryState::HashMismatch:
      return "HASH_MISMATCH";
    case EntryState::HostOutdatedMod:
      return "HOST_OUTDATED_MOD";
    case EntryState::LocalUnsupported:
      return "LOCAL_UNSUPPORTED";
  }
  return "UNKNOWN";
}

// ---- hashes -------------------------------------------------------------------------------

Result<PackageSummary> summarize_package(const ISha256& sha, const PackageEntry& entry) {
  std::vector<const PackageFile*> files;
  files.reserve(entry.files.size());
  for (const PackageFile& f : entry.files) {
    if (!is_valid_package_path(f.path)) {
      return fail(Errc::BadValue);
    }
    files.push_back(&f);
  }
  std::ranges::sort(files,
                    [](const PackageFile* a, const PackageFile* b) { return a->path < b->path; });
  if (std::ranges::adjacent_find(files, [](const PackageFile* a, const PackageFile* b) {
        return a->path == b->path;
      }) != files.end()) {
    return fail(Errc::BadValue);
  }
  if (files.size() > std::numeric_limits<std::uint32_t>::max()) {
    return fail(Errc::TooLarge);
  }

  PackageSummary out;
  out.revision = entry.revision;
  out.file_count = static_cast<std::uint32_t>(files.size());
  Bytes bytes;
  ByteWriter w(bytes);
  w.raw(kPackageMagic);
  w.u32(kPackageFormat);
  w.u32(out.file_count);
  for (const PackageFile* f : files) {
    if (f->size > std::numeric_limits<std::uint64_t>::max() - out.total_size) {
      return fail(Errc::TooLarge);
    }
    out.total_size += f->size;
    w.string(f->path);
    w.u64(f->size);
    w.hash(f->content_sha256);
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  out.content_hash = sha.compute(bytes);
  return out;
}

Hash256 mp_self_digest(const ISha256& sha, std::span<const SyncMod> mods) {
  std::vector<const SyncMod*> own;
  for (const SyncMod& m : mods) {
    if (m.kind == ModKind::MpSelf) {
      own.push_back(&m);
    }
  }
  std::ranges::sort(own, [](const SyncMod* a, const SyncMod* b) { return a->id < b->id; });
  Bytes bytes;
  ByteWriter w(bytes);
  w.raw(kMpSelfMagic);
  w.u32(static_cast<std::uint32_t>(own.size()));
  for (const SyncMod* m : own) {
    w.string(m->id);  // an id over 65535 bytes marks the writer failed; validate_manifest bounds it
    w.u32(m->revision);
    w.hash(m->content_hash);
  }
  return sha.compute(bytes);
}

std::optional<std::uint64_t> parse_modhub_id(std::string_view text) noexcept {
  if (text.empty() || text.size() > 19 || text.front() < '1' || text.front() > '9') {
    return std::nullopt;
  }
  std::uint64_t v = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    v = v * 10U + static_cast<std::uint64_t>(c - '0');
  }
  if (v > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
    return std::nullopt;
  }
  return v;
}

// ---- manifest rules -----------------------------------------------------------------------

void canonicalize(ModSyncManifest& manifest) {
  std::ranges::sort(manifest.dlcs, [](const SyncDlc& a, const SyncDlc& b) { return a.id < b.id; });
  for (SyncModParams& p : manifest.mod_params) {
    std::ranges::sort(p.values, [](const auto& a, const auto& b) { return a.first < b.first; });
  }
  std::ranges::sort(manifest.mod_params, [](const SyncModParams& a, const SyncModParams& b) {
    return a.mod_id < b.mod_id;
  });
}

Result<void> validate_manifest(const ModSyncManifest& manifest) {
  if (manifest.mp_version.size() > kMaxIdBytes) {
    return fail(Errc::BadValue);
  }
  std::set<std::string_view> ids;
  for (const SyncMod& m : manifest.mods) {
    if (!valid_id(m.id) || !ids.insert(m.id).second) {
      return fail(Errc::BadValue);
    }
    switch (m.kind) {
      case ModKind::ModHub:
        if (m.modhub_mod_id == 0 ||
            m.modhub_mod_id >
                static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
          return fail(Errc::BadValue);
        }
        break;
      case ModKind::MpSelf:
      case ModKind::BuiltIn:
      case ModKind::Local:
        if (m.modhub_mod_id != 0) {
          return fail(Errc::BadValue);
        }
        break;
      case ModKind::Dlc:
        return fail(Errc::BadValue);
    }
    if (m.kind != ModKind::Local && zero(m.content_hash)) {
      return fail(Errc::BadValue);
    }
  }
  for (const SyncDlc& d : manifest.dlcs) {
    if (!valid_id(d.id)) {
      return fail(Errc::BadValue);
    }
  }
  if (!strictly_ascending(manifest.dlcs,
                          [](const SyncDlc& d) -> const std::string& { return d.id; })) {
    return fail(Errc::BadValue);
  }
  for (const SyncModParams& p : manifest.mod_params) {
    // "" is the base game settings key of the save; every other id follows the id rule.
    if (p.mod_id.size() > kMaxIdBytes) {
      return fail(Errc::BadValue);
    }
    for (const auto& kv : p.values) {
      if (!valid_id(kv.first)) {
        return fail(Errc::BadValue);
      }
    }
    if (!strictly_ascending(p.values,
                            [](const auto& kv) -> const std::string& { return kv.first; })) {
      return fail(Errc::BadValue);
    }
  }
  if (!strictly_ascending(manifest.mod_params,
                          [](const SyncModParams& p) -> const std::string& { return p.mod_id; })) {
    return fail(Errc::BadValue);
  }
  return {};
}

// ---- host ---------------------------------------------------------------------------------

BuildOutcome build_host_manifest(const ISha256& sha, const IPackageIndex& index,
                                 const HostManifestRequest& request) {
  BuildOutcome out;
  out.manifest.mp_version = request.mp_version;

  const auto block = [&out](SyncError code, const std::string& id) {
    out.blockers.push_back(SyncIssue{code, id, 0});
  };

  std::set<std::string_view> seen;
  for (const HostMod& m : request.mods) {
    if (!valid_id(m.id) || !seen.insert(m.id).second) {
      block(SyncError::ManifestInvalid, m.id);
      continue;
    }
    if (m.kind == ModKind::Local) {
      block(SyncError::HostUnsupportedLocalMod, m.id);
      continue;
    }
    if (m.kind == ModKind::Dlc) {
      block(SyncError::ManifestInvalid, m.id);
      continue;
    }
    std::uint64_t hub_id = 0;
    if (m.kind == ModKind::ModHub) {
      const auto parsed = parse_modhub_id(m.modhub_mod_id);
      if (!parsed) {
        block(SyncError::ManifestInvalid, m.id);
        continue;
      }
      hub_id = *parsed;
    }
    const PackageInfo info = index.lookup(m.id, m.kind);
    if (info.status == PackageLookup::Missing) {
      block(SyncError::HostModMissing, m.id);
      continue;
    }
    if (info.status == PackageLookup::Pending) {
      out.pending = true;
      continue;
    }
    SyncMod mod;
    mod.id = m.id;
    mod.kind = m.kind;
    mod.modhub_mod_id = hub_id;
    mod.revision = info.summary.revision;
    mod.total_size = info.summary.total_size;
    mod.file_count = info.summary.file_count;
    mod.content_hash = info.summary.content_hash;
    out.manifest.mods.push_back(std::move(mod));
  }

  std::set<std::string_view> seen_dlc;
  for (const std::string& id : request.dlcs) {
    if (!valid_id(id) || !seen_dlc.insert(id).second) {
      block(SyncError::ManifestInvalid, id);
      continue;
    }
    const PackageInfo info = index.lookup(id, ModKind::Dlc);
    if (info.status == PackageLookup::Missing) {
      block(SyncError::HostModMissing, id);
    } else if (info.status == PackageLookup::Pending) {
      out.pending = true;
    } else {
      out.manifest.dlcs.push_back(SyncDlc{id, info.summary.revision});
    }
  }

  out.manifest.mod_params = request.mod_params;
  canonicalize(out.manifest);
  out.manifest.mp_digest = mp_self_digest(sha, out.manifest.mods);
  if (out.blockers.empty() && !out.pending && !validate_manifest(out.manifest)) {
    block(SyncError::ManifestInvalid, "");
  }
  return out;
}

// ---- join ---------------------------------------------------------------------------------

ModSyncDiff diff_manifest(const ModSyncManifest& manifest, const LocalInventory& local,
                          const DiffOptions& options) {
  ModSyncDiff out;
  if (manifest.protocol_version != kModSyncProtocol) {
    out.issues.push_back(SyncIssue{SyncError::ProtocolMismatch, "", 0});
    return out;
  }

  const auto add = [&out](const DiffEntry& e) {
    out.entries.push_back(e);
    if (e.state == EntryState::Pending) {
      out.pending = true;
    }
  };
  const auto issue = [&out](SyncError code, const std::string& id) {
    out.issues.push_back(SyncIssue{code, id, 0});
  };

  // The MF3 mods themselves come first: a different build cannot play together.
  {
    DiffEntry e;
    e.id = "mf3";
    e.kind = ModKind::MpSelf;
    if (!local.mp_digest) {
      e.state = EntryState::Pending;
    } else if (local.mp_version != manifest.mp_version || *local.mp_digest != manifest.mp_digest) {
      e.state = EntryState::MpModMismatch;
      issue(SyncError::MpModMismatch, "");
    } else {
      e.state = EntryState::Match;
    }
    add(e);
  }

  std::map<std::string_view, const LocalMod*> installed;
  for (const LocalMod& m : local.mods) {
    installed.emplace(m.id, &m);
  }
  const std::set<std::string_view> downloaded(options.downloaded.begin(), options.downloaded.end());
  const std::set<std::string_view> dlcs(local.dlcs.begin(), local.dlcs.end());

  for (const SyncDlc& d : manifest.dlcs) {
    DiffEntry e;
    e.id = d.id;
    e.kind = ModKind::Dlc;
    if (dlcs.contains(d.id)) {
      e.state = EntryState::DlcOk;
    } else {
      e.state = EntryState::MissingDlc;
      issue(SyncError::MissingDlc, d.id);
    }
    add(e);
  }

  for (const SyncMod& m : manifest.mods) {
    DiffEntry e;
    e.id = m.id;
    e.kind = m.kind;
    e.modhub_mod_id = m.modhub_mod_id;
    e.total_size = m.total_size;
    const auto it = installed.find(m.id);
    const LocalMod* have = it == installed.end() ? nullptr : it->second;

    if (m.kind == ModKind::Local || m.kind == ModKind::Dlc) {
      e.state = EntryState::LocalUnsupported;
      issue(SyncError::LocalUnsupported, m.id);
    } else if (m.kind == ModKind::MpSelf) {
      // the aggregate above is authoritative; a file that is not there at all is reported here
      e.state = have != nullptr ? EntryState::Match : EntryState::MpModMismatch;
      if (have == nullptr) {
        issue(SyncError::MpModMismatch, m.id);
      }
    } else if (have == nullptr) {
      if (m.kind == ModKind::BuiltIn) {
        e.state = EntryState::MissingBuiltIn;
        issue(SyncError::MissingBuiltIn, m.id);
      } else {
        e.state = EntryState::MissingModHub;
        out.downloads.push_back(DownloadRequest{m.id, m.modhub_mod_id, m.total_size});
      }
    } else if (m.kind == ModKind::ModHub && have->source != "mod.io") {
      e.state = EntryState::StagingOverride;
      issue(SyncError::StagingOverride, m.id);
    } else if (!have->content_hash) {
      e.state = EntryState::Pending;
    } else if (*have->content_hash == m.content_hash) {
      e.state = EntryState::Match;
    } else if (downloaded.contains(m.id)) {
      e.state = EntryState::HostOutdatedMod;
      issue(SyncError::HostOutdatedMod, m.id);
    } else {
      e.state = EntryState::HashMismatch;
      issue(SyncError::HashMismatch, m.id);
    }
    add(e);
  }

  if (!out.downloads.empty() && !local.modhub_logged_in) {
    out.issues.push_back(SyncIssue{SyncError::ModhubNotLoggedIn, "",
                                   static_cast<std::uint32_t>(out.downloads.size())});
  }
  out.ready = !out.pending && out.issues.empty() && out.downloads.empty();
  return out;
}

// ---- status -------------------------------------------------------------------------------

ModSyncStatus status_for(const ModSyncDiff& diff, const DownloadProgress& progress) {
  ModSyncStatus s;
  s.completed = progress.completed;
  s.total = progress.total;
  s.active_mod = progress.active_mod;
  s.issues = diff.issues;
  s.issues.insert(s.issues.end(), progress.failures.begin(), progress.failures.end());
  if (!s.issues.empty()) {
    s.state = SyncState::Failed;
  } else if (progress.running) {
    s.state = SyncState::Downloading;
  } else if (progress.verifying) {
    s.state = SyncState::Verifying;
  } else if (diff.ready) {
    s.state = SyncState::Ready;
  } else {
    s.state = SyncState::Checking;
  }
  return s;
}

}  // namespace mf3::core
