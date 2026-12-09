#pragma once

// Bridge side of the menu's mod synchronization routes, as typed data (docs/MOD_SYNC.md §6): the
// conversions between the Lua tables of the main-menu tile (mod/mf3_menu) and the core model
// (core/modset/mod_sync.hpp), and the answer of `lobby.hashes`. The text codec of the channel
// (docs/research/menu_lobby_lua.md §4) and the route dispatch are separate work; these structs
// mirror the decoded tables field for field, so that codec only moves values.
//
// Portable, no game headers. Nothing here has run in the game.

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mf3/bridge/package_index.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

// 64 lower-case hex digits, and back (nullopt for any other input, including upper case).
[[nodiscard]] std::string to_hex(const mf3::core::Hash256& hash);
[[nodiscard]] std::optional<mf3::core::Hash256> from_hex(std::string_view text);

// ---- lobby.hashes -------------------------------------------------------------------------

// Request {mods{...}, mp_mods{...}}: `mods` are ids whose own content hash is wanted; `mp_mods` are
// the MF3 mods whose aggregate digest (mp_self_digest) is wanted. The join passes the ids of the
// manifest entries of kind mp_self, so that its digest covers the same set as the host's.
struct LobbyHashesRequest {
  std::vector<std::string> mods;
  std::vector<std::string> mp_mods;
};

// Reply {pending, hashes{[id]=hex}, mp_self=hex, unavailable{...}}. `hashes` holds every requested
// id that is ready, even while `pending` is true for others. `unavailable` lists ids that cannot be
// hashed: not installed as far as the bridge can see, installed more than once, or unreadable.
// `mp_self` is empty until every id of `mp_mods` is ready; it stays empty when one is unavailable.
struct LobbyHashesReply {
  bool pending = false;
  std::vector<std::pair<std::string, std::string>> hashes;
  std::string mp_self;
  std::vector<std::string> unavailable;
};

[[nodiscard]] LobbyHashesReply handle_lobby_hashes(const mf3::core::ISha256& sha,
                                                   const HashingPackageIndex& index,
                                                   const LobbyHashesRequest& request);

// ---- the menu's manifest ------------------------------------------------------------------

// One entry of manifest.mods of mf3_menu_manifest.lua. `content_hash` is added by the bridge
// (the Lua host cannot read files); a manifest built by the menu has none.
struct MenuMod {
  std::string mod_id;
  std::string kind;  // "mp_self", "builtin", "modhub" or "local"
  std::string source;
  std::string name;
  std::string modhub_mod_id;  // decimal string, empty when none
  std::uint32_t order = 0;    // 1-based position in the load order
  std::uint32_t revision = 0;
  std::uint64_t size = 0;
  std::uint32_t file_count = 0;
  std::string content_hash;  // lower-case hex, empty when unknown
};

struct MenuManifest {
  std::uint32_t rev = 1;  // the menu re-diffs when this changes
  std::string mp_version;
  std::string mp_content_hash;  // mp_self.content_hash: lower-case hex of mp_digest
  std::vector<MenuMod> mods;    // load order
  std::vector<std::string> dlcs;
  std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::int64_t>>>> mod_params;
};

// lobby.host: the menu's classification of the save becomes the request of build_host_manifest.
// BadValue for an unknown kind, an empty id, a "dlc" kind (DLCs have their own list) or a key that
// is repeated within one mod's parameters.
[[nodiscard]] mf3::core::Result<mf3::core::HostManifestRequest> to_host_request(
    const MenuManifest& menu);

// The manifest as the menu expects it, with hashes, sizes and the MF3 digest.
[[nodiscard]] MenuManifest to_menu_manifest(const mf3::core::ModSyncManifest& manifest,
                                            std::uint32_t rev);

// ---- lobby.mod_status ---------------------------------------------------------------------

struct MenuModStatus {
  std::string state;  // "CHECKING", "DOWNLOADING", "VERIFYING", "READY" or "FAILED"
  std::uint32_t completed = 0;
  std::uint32_t total = 0;
  std::string active;
  std::vector<std::string> errors;  // SyncError names, plus menu-only codes such as LOAD_FAILED
};

struct MenuStatusResult {
  mf3::core::ModSyncStatus status;
  // Codes that are not a SyncError (the menu reports LOAD_FAILED for a failed world load). They
  // are not part of MOD_SYNC_STATUS; the status is FAILED anyway when the menu says so.
  std::vector<std::string> unmapped;
};

// BadValue for an unknown state.
[[nodiscard]] mf3::core::Result<MenuStatusResult> to_sync_status(const MenuModStatus& menu);

}  // namespace mf3::bridge
