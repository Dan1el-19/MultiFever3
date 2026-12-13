#pragma once

// Route dispatch of the `lobby.*` channel between the main-menu tile (mod/mf3_menu) and the bridge
// (docs/research/menu_lobby_lua.md §3-§4, docs/MOD_SYNC.md §8). One request body in, one reply body
// out, never blocking: hashing runs on the index worker, the lobby on its own thread.
//
// Implemented here: `lobby.hashes` (complete), `lobby.refresh_index` (forget the scan and every
// hash so that packages installed since, such as Mod Hub downloads, are found; answers `pending`
// until the rescan is done), `lobby.host` (validation, the host manifest with its blockers, retried
// on every call while a hash is pending), `lobby.mod_status` (typed, kept as the local player's
// last status), `lobby.snapshot`. The routes that need the network layer (`join`, `leave`, `ready`,
// `start`, `loaded`, `fetch_save`, `kick`, `change_save`) and the player list go through
// `IMenuLobbyNet`, whose implementation belongs to the `net/` work: without one they answer
// `err:NET_UNAVAILABLE`.
//
// Portable, no game headers. Nothing here has run in the game.

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/bridge/menu_ipc.hpp"
#include "mf3/bridge/menu_mod_sync.hpp"
#include "mf3/bridge/package_index.hpp"
#include "mf3/core/modset/mod_sync.hpp"

namespace mf3::bridge {

struct LobbyError {
  std::string code;
  std::string detail;
};

// What the lobby needs from the network layer. A call returns at once; an error is a code from the
// menu's vocabulary (SyncError names, `port_in_use`, `connect_failed`, ...) with a detail line.
class IMenuLobbyNet {
 public:
  struct Player {
    std::string name;
    bool ready = false;
    bool loaded = false;
    bool self = false;
    std::int64_t ping_ms = -1;                           // negative: unknown
    std::optional<mf3::core::ModSyncStatus> mod_status;  // last MOD_SYNC_STATUS of this player
    std::uint32_t id = 0;  // host only: the client id kick() takes, 0 for the host itself
  };
  struct State {
    std::string phase = "idle";  // idle|hosting|connecting|lobby|loading|started|closed
    std::string role;            // host|join, empty when idle
    std::optional<LobbyError> error;
    std::vector<Player> players;  // the host first
    std::string save_name;
    std::string save_match;  // "", "match" or "mismatch"
    // Join: the local save to load when it is not `save_name` (a save received in the lobby
    // under another name because a save of that name already exists, D-129).
    std::string save_stored_name;
    // Join: the save transfer in the lobby (D-128, D-129). `state` is "", "requested",
    // "receiving", "done" or "failed"; `error` a lobby_save_error_name() when failed.
    struct SaveTransfer {
      std::string state;
      std::uint64_t received = 0;
      std::uint64_t total = 0;
      std::string error;
    };
    SaveTransfer save_transfer;
    std::optional<mf3::core::ModSyncManifest> manifest;  // join: received from the host
    std::uint32_t manifest_rev = 0;                      // changes when a new manifest arrived
    // Host: another save selected in the open lobby is being checked (D-131); the last refusal
    // of such a change, cleared by the next one. The lobby stays open either way.
    bool save_changing = false;
    std::optional<LobbyError> save_change_error;
    bool start_requested = false;
    bool session_start = false;
  };
  struct HostParams {
    std::string name;
    std::uint16_t port = 0;
    std::string save_name;
    bool autosave = true;
    bool auto_resync = true;
  };

  IMenuLobbyNet() = default;
  IMenuLobbyNet(const IMenuLobbyNet&) = delete;
  IMenuLobbyNet& operator=(const IMenuLobbyNet&) = delete;
  IMenuLobbyNet(IMenuLobbyNet&&) = delete;
  IMenuLobbyNet& operator=(IMenuLobbyNet&&) = delete;
  virtual ~IMenuLobbyNet() = default;

  [[nodiscard]] virtual std::optional<LobbyError> host(
      const HostParams& params, const mf3::core::ModSyncManifest& manifest) = 0;
  [[nodiscard]] virtual std::optional<LobbyError> join(const std::string& name,
                                                       const std::string& address,
                                                       std::uint16_t port) = 0;
  virtual void leave() = 0;
  virtual void set_ready(bool ready) = 0;
  [[nodiscard]] virtual std::optional<LobbyError> start() = 0;
  virtual void loaded() = 0;
  // Join side: the local diff state, to be sent to the host as MOD_SYNC_STATUS.
  virtual void report_mod_status(const mf3::core::ModSyncStatus& status) = 0;
  // Join side: asks the host for its save again (the first request is automatic when the local
  // save differs or is missing). The default refuses: a layer without the save transfer.
  [[nodiscard]] virtual std::optional<LobbyError> fetch_save() {
    return LobbyError{"bad_request", "save transfer"};
  }
  // Host, in the lobby before the start: closes the connection of player `id` (Player::id) with
  // the reason KICKED (D-130).
  [[nodiscard]] virtual std::optional<LobbyError> kick(std::uint32_t /*id*/) {
    return LobbyError{"bad_request", "kick"};
  }
  // Host, in the lobby before the start: selects another save with its manifest (D-131). The
  // save is hashed on the pump thread; then every join gets the new manifest and save, and every
  // ready mark is cleared. Until then the old save stays selected (State::save_changing).
  [[nodiscard]] virtual std::optional<LobbyError> change_save(
      const std::string& /*save_name*/, const mf3::core::ModSyncManifest& /*manifest*/) {
    return LobbyError{"bad_request", "save change"};
  }
  [[nodiscard]] virtual State state() const = 0;
};

// Menu manifest <-> channel tables (field names are the Lua ones, mf3_menu_manifest.lua).
[[nodiscard]] ipc::Value to_value(const MenuManifest& manifest);

struct ManifestParse {
  std::optional<MenuManifest> manifest;
  std::string error;  // the path of the first bad field, empty on success
};
[[nodiscard]] ManifestParse manifest_from_value(const ipc::Value& table);

class MenuRoutes {
 public:
  // `sha`, `index` and `net` must outlive the router; `net` may be null (see the header comment).
  MenuRoutes(const mf3::core::ISha256& sha, HashingPackageIndex& index,
             IMenuLobbyNet* net = nullptr);

  // The reply body for one request body. Thread safe, never throws, always answers.
  [[nodiscard]] std::string handle(std::string_view body);

 private:
  struct HostState {
    MenuManifest menu;  // as received
    IMenuLobbyNet::HostParams params;
    std::optional<mf3::core::ModSyncManifest> built;
    bool started = false;  // IMenuLobbyNet::host() was called with the built manifest
  };

  [[nodiscard]] ipc::Reply route_hashes(const ipc::Value& fields) const;
  [[nodiscard]] ipc::Reply route_host(const ipc::Value& fields);
  [[nodiscard]] ipc::Reply route_join(const ipc::Value& fields);
  [[nodiscard]] ipc::Reply route_ready(const ipc::Value& fields);
  [[nodiscard]] ipc::Reply route_mod_status(const ipc::Value& fields);
  [[nodiscard]] ipc::Reply route_change_save(const ipc::Value& fields);
  [[nodiscard]] ipc::Reply dispatch(const ipc::Request& request);

  void advance_host();    // build the manifest (again) and start the host once it is complete
  void advance_change();  // the same for a save selected in the open lobby (D-131)
  void clear_session();
  [[nodiscard]] ipc::Value snapshot() const;

  const mf3::core::ISha256& sha_;
  HashingPackageIndex& index_;
  IMenuLobbyNet* net_;

  mutable std::mutex mutex_;
  std::optional<HostState> host_;
  std::optional<LobbyError> last_error_;  // the last failure of a host start, shown in the snapshot
  std::vector<mf3::core::SyncIssue> last_blockers_;
  std::optional<MenuModStatus> self_status_;  // last lobby.mod_status of this player
  // Host: a save selected in the open lobby whose manifest is still being built (D-131), and the
  // last refusal of such a change before it reached the network layer.
  struct ChangeState {
    MenuManifest menu;
    std::string save_name;
  };
  std::optional<ChangeState> change_;
  std::optional<LobbyError> change_error_;
};

}  // namespace mf3::bridge
