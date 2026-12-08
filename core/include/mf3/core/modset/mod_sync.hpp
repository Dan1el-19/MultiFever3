#pragma once

// Mod synchronization model (docs/MOD_SYNC.md, specification: docs/research/mod_sync.md).
//
// The host describes the mods of its save in a ModSyncManifest (load order, Mod Hub ids,
// per-package SHA-256 content hash, modParams). A joining player diffs that manifest against
// the local installation before the world is loaded. This header is the pure part: data
// model, host-side build, join-side diff and the status mapping. It touches no file, no game
// API and no socket; everything the game or the disk provides comes through IPackageIndex
// (host) and LocalInventory (join), so the logic runs in CI with mocks. The byte format of the
// messages is in mod_sync_codec.hpp. Transport (MOD_MANIFEST, MOD_SYNC_STATUS) is net/ work.
//
// Scope of v1 (mod_sync.md §1): sources builtin, dlc, modhub and the MF3 mods themselves; a
// local mod (UserMods, StagingArea) blocks the host and is never transferred.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mf3/core/hash.hpp"
#include "mf3/core/modset/mod_manifest.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

constexpr std::uint32_t kModSyncProtocol = 1;
constexpr std::uint32_t kCapModhubSync = 1U << 0;

// Where a package comes from. Dlc is used by the diff only; a DLC never travels in
// ModSyncManifest::mods (it has its own list: no file transfer, mod_sync.md §1).
enum class ModKind : std::uint8_t {
  MpSelf = 0,   // a mod of MultiFever3 itself ("mp_self")
  BuiltIn = 1,  // <game>/mods/release ("BuiltInMods")
  ModHub = 2,   // mod.io ("mod.io"): the only kind that can be downloaded
  Local = 3,    // UserMods or StagingArea: not supported in v1
  Dlc = 4,
};

struct SyncMod {
  std::string id;  // modId of mod.json; the position in the vector is the load order
  ModKind kind = ModKind::ModHub;
  std::uint64_t modhub_mod_id =
      0;  // decimal mod.io id (Modhub.ModId.value); 0 unless kind == ModHub
  std::uint32_t revision = 0;
  std::uint64_t total_size = 0;  // bytes of the hashed files; shown to the player before a download
  std::uint32_t file_count = 0;
  Hash256 content_hash{};  // package_content_hash; non-zero except for kind == Local
};

struct SyncDlc {
  std::string id;
  std::uint32_t revision = 0;
};

// modParams of the save: modId (or "" for the base game settings) to key to integer.
// TF3 keeps the 1-based selected index (mod_sync.md §7.2); the values are passed through.
struct SyncModParams {
  std::string mod_id;
  std::vector<std::pair<std::string, std::int64_t>>
      values;  // sorted by key in a canonical manifest
};

struct ModSyncManifest {
  std::uint32_t protocol_version = kModSyncProtocol;
  std::uint32_t capabilities = kCapModhubSync;
  std::string mp_version;                 // version of the MF3 mods; compared as a string
  Hash256 mp_digest{};                    // mp_self_digest over the MpSelf entries of `mods`
  std::vector<SyncDlc> dlcs;              // sorted by id
  std::vector<SyncMod> mods;              // active mods in the load order of the save
  std::vector<SyncModParams> mod_params;  // sorted by mod_id
};

// ---- errors and states --------------------------------------------------------------------

// The codes of the error matrix (mod_sync.md §6), plus the ones the diff adds.
enum class SyncError : std::uint8_t {
  ProtocolMismatch = 1,     // PROTOCOL_MISMATCH
  MpModMismatch,            // MP_MOD_MISMATCH
  MissingDlc,               // MISSING_DLC
  MissingBuiltIn,           // MISSING_BUILTIN
  StagingOverride,          // STAGING_OVERRIDE
  HashMismatch,             // HASH_MISMATCH
  HostOutdatedMod,          // HOST_OUTDATED_MOD
  LocalUnsupported,         // LOCAL_UNSUPPORTED (join side: the manifest lists a local mod)
  HostUnsupportedLocalMod,  // HOST_UNSUPPORTED_LOCAL_MOD (host side: blocks the lobby)
  HostModMissing,           // HOST_MOD_MISSING (host side: an active mod is not installed)
  ManifestInvalid,          // MANIFEST_INVALID
  ModhubNotLoggedIn,        // MODHUB_NOT_LOGGED_IN
  ModhubUnavailable,        // MODHUB_UNAVAILABLE (reported by the downloader)
  InsufficientSpace,        // INSUFFICIENT_SPACE (reported by the downloader)
  RestartRequired,          // RESTART_REQUIRED (reported by the downloader)
};

struct SyncIssue {
  SyncError code = SyncError::ManifestInvalid;
  std::string mod_id;       // empty when the issue is not about one mod
  std::uint32_t count = 0;  // ModhubNotLoggedIn: number of mods that need a download
  friend bool operator==(const SyncIssue&, const SyncIssue&) = default;
};

[[nodiscard]] std::string_view to_string(SyncError e) noexcept;
[[nodiscard]] std::string_view to_string(ModKind k) noexcept;

// State of one entry in the diff. The names of the states match the Lua diff of the menu tile
// (mod/mf3_menu, mf3_menu_modcheck.lua), see docs/MOD_SYNC.md §6.
enum class EntryState : std::uint8_t {
  Match,
  Pending,  // the local hash is not computed yet; repeat the diff
  DlcOk,
  MissingDlc,
  MissingModHub,  // not installed; downloadable when the manifest has a Mod Hub id
  MissingBuiltIn,
  MpModMismatch,
  StagingOverride,  // installed, but from outside Mod Hub, so it shadows the Mod Hub copy
  HashMismatch,     // installed with different content
  HostOutdatedMod,  // content differs although this lobby downloaded the mod
  LocalUnsupported,
};

[[nodiscard]] std::string_view to_string(EntryState s) noexcept;

// ---- package summary ----------------------------------------------------------------------

// What the manifest says about one package, computed from its hashed files.
struct PackageSummary {
  std::uint32_t revision = 0;
  std::uint64_t total_size = 0;
  std::uint32_t file_count = 0;
  Hash256 content_hash{};
};

// SHA-256 over "MF3PKGH\0", u32 format 1, u32 file count and the files sorted bytewise by path
// (string path, u64 size, hash). The file set is the one of game_bridge/mod_collect
// (is_hashed_package_file): mod.json and content/** without the generated caches, so an engine
// regenerated cache never makes two identical installs differ (mod_sync.md §3). Errors: BadValue
// for an invalid or duplicate path.
[[nodiscard]] Result<PackageSummary> summarize_package(const ISha256& sha,
                                                       const PackageEntry& entry);

// SHA-256 over "MF3MPSLF", u32 count and the MpSelf entries sorted by id (string id, u32 revision,
// hash). The digest of all MF3 mods of one machine; the host puts it in the manifest, the join
// computes it from its own MF3 mods.
[[nodiscard]] Hash256 mp_self_digest(const ISha256& sha, std::span<const SyncMod> mods);

// Parses a Mod Hub id as the game stores it (decimal digits, no sign, no leading zero, fits in
// 63 bits, non-zero). nullopt otherwise.
[[nodiscard]] std::optional<std::uint64_t> parse_modhub_id(std::string_view text) noexcept;

// Sorts dlcs and modParams and the keys of each, the order the codec requires. The load order
// of `mods` is never touched.
void canonicalize(ModSyncManifest& manifest);

// Structural rules of a manifest as the codec enforces them: unique non-empty ids (at most 255
// bytes), kind and Mod Hub id consistent, no Dlc kind in `mods`, a non-zero content hash for
// every entry but Local, dlcs and modParams strictly ascending. BadValue otherwise.
[[nodiscard]] Result<void> validate_manifest(const ModSyncManifest& manifest);

// ---- host side ----------------------------------------------------------------------------

enum class PackageLookup : std::uint8_t {
  Ready,
  Pending,  // being hashed on a worker thread; ask again
  Missing,  // not installed
};

struct PackageInfo {
  PackageLookup status = PackageLookup::Missing;
  PackageSummary summary;
};

// Port: the installed packages of this machine. Production: game_bridge, from mod_collect +
// summarize_package on a worker thread. Tests: a map.
class IPackageIndex {
 public:
  IPackageIndex() = default;
  IPackageIndex(const IPackageIndex&) = delete;
  IPackageIndex& operator=(const IPackageIndex&) = delete;
  IPackageIndex(IPackageIndex&&) = delete;
  IPackageIndex& operator=(IPackageIndex&&) = delete;
  virtual ~IPackageIndex() = default;

  [[nodiscard]] virtual PackageInfo lookup(std::string_view mod_id, ModKind kind) const = 0;
};

// One active mod of the host's save, classified by the menu (mf3_menu_manifest.lua).
struct HostMod {
  std::string id;
  ModKind kind = ModKind::ModHub;  // Dlc is not allowed here: DLCs go to HostManifestRequest::dlcs
  std::string modhub_mod_id;       // Modhub.ModId.value; only for kind == ModHub
};

struct HostManifestRequest {
  std::string mp_version;
  std::vector<HostMod> mods;      // load order of the save
  std::vector<std::string> dlcs;  // active DLC ids
  std::vector<SyncModParams> mod_params;
};

struct BuildOutcome {
  ModSyncManifest manifest;         // complete only when ok()
  std::vector<SyncIssue> blockers;  // why the lobby cannot open
  bool pending = false;             // a hash is not ready: call again
  [[nodiscard]] bool ok() const noexcept { return blockers.empty() && !pending; }
};

// REJECT_UNSUPPORTED, BUILD_MANIFEST (mod_sync.md §5): rejects local mods
// (HostUnsupportedLocalMod), installed-nowhere mods (HostModMissing), a Mod Hub mod without a valid
// Mod Hub id and duplicates (ManifestInvalid), and fills the manifest from `index`. Blockers are
// collected, not first-fail.
[[nodiscard]] BuildOutcome build_host_manifest(const ISha256& sha, const IPackageIndex& index,
                                               const HostManifestRequest& request);

// ---- join side ----------------------------------------------------------------------------

struct LocalMod {
  std::string id;
  std::string source;  // ModRep:getModSource: "mod.io", "BuiltInMods", "UserMods", "StagingArea"
  std::uint32_t revision = 0;
  std::optional<Hash256> content_hash;  // nullopt: not computed yet
};

struct LocalInventory {
  std::vector<LocalMod> mods;     // everything ModRep lists
  std::vector<std::string> dlcs;  // installed DLC ids
  bool modhub_logged_in = false;  // api.modhub.getUserInfo(backendId) ~= nil
  std::string mp_version;
  std::optional<Hash256> mp_digest;  // mp_self_digest of the local MF3 mods; nullopt: pending
};

struct DiffOptions {
  // Ids this lobby installed itself. A hash mismatch on them after the download means the host's
  // copy is older than Mod Hub's (HostOutdatedMod) instead of a plain mismatch.
  std::vector<std::string> downloaded;
};

struct DiffEntry {
  std::string id;
  ModKind kind = ModKind::ModHub;
  EntryState state = EntryState::Pending;
  std::uint64_t modhub_mod_id = 0;
  std::uint64_t total_size = 0;
};

struct DownloadRequest {
  std::string id;
  std::uint64_t modhub_mod_id = 0;
  std::uint64_t total_size = 0;
};

struct ModSyncDiff {
  std::vector<DiffEntry> entries;          // MF3 mods, DLCs, then the mods in load order
  std::vector<SyncIssue> issues;           // every issue blocks the start
  std::vector<DownloadRequest> downloads;  // missing Mod Hub mods, in load order
  bool pending = false;
  bool ready = false;  // nothing pending, no issue, nothing to download
};

// DIFF_LOCAL_MODS and the preflight of mod_sync.md §5. Call again while `pending`, and after
// a download (POST_INSTALL_VERIFY) with the ids the downloader installed in `options`.
[[nodiscard]] ModSyncDiff diff_manifest(const ModSyncManifest& manifest,
                                        const LocalInventory& local,
                                        const DiffOptions& options = {});

// ---- status -------------------------------------------------------------------------------

enum class SyncState : std::uint8_t { Checking = 0, Downloading, Verifying, Ready, Failed };

// The MOD_SYNC_STATUS payload (mod_sync.md §4).
struct ModSyncStatus {
  SyncState state = SyncState::Checking;
  std::uint32_t completed = 0;
  std::uint32_t total = 0;
  std::string active_mod;
  std::vector<SyncIssue> issues;
  friend bool operator==(const ModSyncStatus&, const ModSyncStatus&) = default;
};

struct DownloadProgress {
  bool running = false;    // the downloader is subscribed or waiting for installs
  bool verifying = false;  // installs are finished, the diff is being repeated
  std::uint32_t completed = 0;
  std::uint32_t total = 0;
  std::string active_mod;
  std::vector<SyncIssue> failures;  // ModhubUnavailable, InsufficientSpace, RestartRequired
};

// Failed when there is any issue or failure; Downloading while the downloader runs; Verifying
// while it re-checks; Ready when the diff is ready; Checking otherwise (pending hashes, or a
// download that has not started).
[[nodiscard]] ModSyncStatus status_for(const ModSyncDiff& diff, const DownloadProgress& progress);

}  // namespace mf3::core
