#pragma once

// MenuLobbyService: everything the main-menu lobby needs on the bridge side, in one object the
// Windows glue creates for `sync=menu` (D-127). It owns the package index with its hashing worker,
// the network adapter (NetMenuLobby) and the route dispatch (MenuRoutes), answers the `lobby.*`
// requests of the menu tile (handle(), registered on the os.getenv IPC channel) and hands the
// started session to SyncRuntime (IMenuSessionSource).
//
// The save named in `lobby.host` / LOBBY_STATE is looked up in `save_dir` as `<name>.sav`:
// [HYPOTHESIS] the menu's save name is the file stem the game shows in its load dialog (probe M7,
// docs/research/menu_tile.md §7). A name that is not a plain file name has no hash. The same
// folder serves the host's save to joins and stores a save a join receives (D-129).
//
// Portable, no game headers. Nothing here has run in the game.

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/bridge/lobby_save_files.hpp"
#include "mf3/bridge/menu_lobby_net.hpp"
#include "mf3/bridge/menu_routes.hpp"
#include "mf3/bridge/menu_session.hpp"
#include "mf3/bridge/mod_collect.hpp"
#include "mf3/bridge/package_index.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/types.hpp"
#include "mf3/net/session.hpp"

namespace mf3::bridge {

// `<save_dir>/<name>.sav` (".sav" not appended twice), or nullopt when `name` is empty, ".", "..",
// longer than 255 bytes or holds a path separator, a drive colon or a control character.
[[nodiscard]] std::optional<std::filesystem::path> menu_save_file(
    const std::filesystem::path& save_dir, std::string_view name);

// SHA-256 of that file, nullopt when the name is refused or the file cannot be read.
[[nodiscard]] std::optional<mf3::core::Hash256> menu_save_sha256(
    const IFileHasher& hasher, const std::filesystem::path& save_dir, std::string_view name);

class MenuLobbyService final : public IMenuSessionSource {
 public:
  struct Options {
    // Must outlive the service.
    const mf3::core::ISha256* sha = nullptr;
    const IFileHasher* hasher = nullptr;
    ModRoots roots;
    std::filesystem::path modhub_dir;  // empty: no Mod Hub packages are found
    std::filesystem::path save_dir;
    // Bases of the session configurations (SyncRuntime's session_host_config /
    // session_client_config with the hook and mod digests of this process).
    mf3::net::HostConfig host_config;
    mf3::net::ClientConfig client_config;
    // Full-save resync of the session (both or neither; non-owning, must outlive the session).
    mf3::core::ISaveProvider* save_provider = nullptr;
    const mf3::core::ISha256* resync_sha256 = nullptr;
    std::unique_ptr<ILobbyTransport> transport;
    // The bridge runs the index worker and the lobby pump on their own threads; tests set false
    // and call pump_once().
    bool run_threads = true;
    std::function<mf3::net::TimeMs()> clock;
  };

  explicit MenuLobbyService(Options options);
  ~MenuLobbyService() override;
  MenuLobbyService(const MenuLobbyService&) = delete;
  MenuLobbyService& operator=(const MenuLobbyService&) = delete;
  MenuLobbyService(MenuLobbyService&&) = delete;
  MenuLobbyService& operator=(MenuLobbyService&&) = delete;

  // One `lobby.*` request body in, the reply body out. Thread safe, never blocks on disk or
  // the network.
  [[nodiscard]] std::string handle(std::string_view body);

  // Tests without threads: one step of the index (all pending hashing) and of the lobby pump.
  void pump_once(mf3::net::TimeMs now_ms);

  [[nodiscard]] NetMenuLobby& lobby() noexcept { return lobby_; }

  [[nodiscard]] MenuSession take_started_session() override;
  [[nodiscard]] bool session_pending() const override;

 private:
  [[nodiscard]] NetMenuLobby::Options lobby_options(Options& options);

  HashingPackageIndex index_;
  FolderLobbySaveSink save_sink_;  // before the lobby that writes into it
  NetMenuLobby lobby_;
  MenuRoutes routes_;
  std::unique_ptr<IndexWorker> worker_;  // last: stopped first, before the index goes
};

}  // namespace mf3::bridge
