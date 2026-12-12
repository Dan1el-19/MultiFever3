#pragma once

// NetMenuLobby: the IMenuLobbyNet of the main-menu tile implemented over the lobby phase of `net/`
// (docs/MOD_SYNC.md §9, docs/PROTOCOL.md §3.1). It owns one LockstepHost or LockstepClient that
// lives in the menu, before any world exists, and pumps it on its own thread (or through
// pump_once() in tests). The menu side (MenuRoutes) only calls the IMenuLobbyNet methods, which
// return at once: connecting and save hashing run on the pump thread without the lock.
//
// Mapping (IMenuLobbyNet -> net/):
//   host        bind the listener, hash the save, LockstepHost with the manifest
//               (set_mod_manifest) and the lobby details (set_lobby_details)
//   join        connect, LockstepClient with kCapModhubSync; the manifest (ClientModManifest),
//               the save and the other players (LOBBY_STATE) come from the host
//   set_ready   host: its own mark in LOBBY_STATE; join: LOBBY_READY
//   report_mod_status   join: MOD_SYNC_STATUS (send_mod_status)
//   start       host: every client marked ready and reported Ready (lobby_ready), then lobby_start
//   loaded      host: its own world is loaded; join: JOIN_READY with the hash of the local save
//   session_start   host: its world and every client loaded (HostClientReady);
//                   join: SESSION_START (ClientSessionStarted)
//
//   fetch_save  join: LOBBY_SAVE_REQ for the host's save (D-128, D-129)
//   kick        host: LockstepHost::kick with the reason KICKED (D-130)
//   change_save host: hash the new save, then LockstepHost::set_lobby_save (D-131)
//
// Not here: driving ticks (the started session is handed to the in-game runtime through
// take_started_session(), which SyncRuntime consumes in `sync=menu`, D-127). After the start and
// until the hand-over the pump only polls the session (heartbeats) and leaves its events for the
// runtime. Portable, no game headers. Nothing here has run in the game.

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "mf3/bridge/lobby_save_files.hpp"
#include "mf3/bridge/menu_routes.hpp"
#include "mf3/bridge/menu_session.hpp"
#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/net/transport.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/types.hpp"
#include "mf3/net/session.hpp"

namespace mf3::bridge {

// The sockets of the lobby, behind an interface so that the tests run on the in-memory transport.
class ILobbyTransport {
 public:
  ILobbyTransport() = default;
  ILobbyTransport(const ILobbyTransport&) = delete;
  ILobbyTransport& operator=(const ILobbyTransport&) = delete;
  ILobbyTransport(ILobbyTransport&&) = delete;
  ILobbyTransport& operator=(ILobbyTransport&&) = delete;
  virtual ~ILobbyTransport() = default;

  // Host: starts listening on `port` (0: any free port). Called on the menu thread; fast.
  [[nodiscard]] virtual mf3::core::Result<void> listen(std::uint16_t port) = 0;
  // Host: one pending connection or nullopt. Called on the pump thread.
  [[nodiscard]] virtual std::optional<std::unique_ptr<mf3::core::ITransport>> accept() = 0;
  // The port actually listened on, 0 when not listening.
  [[nodiscard]] virtual std::uint16_t local_port() const = 0;
  virtual void close_listener() = 0;
  // Join: opens a connection. Called on the pump thread without the lock; may block for the
  // connect timeout.
  [[nodiscard]] virtual mf3::core::Result<std::unique_ptr<mf3::core::ITransport>> connect(
      std::string_view address, std::uint16_t port) = 0;
};

// TCP (TcpListener on the wildcard address, dual stack; TcpStream::connect).
[[nodiscard]] std::unique_ptr<ILobbyTransport> make_tcp_lobby_transport(
    std::uint32_t connect_timeout_ms = 5000);

class NetMenuLobby final : public IMenuLobbyNet, public IMenuSessionSource {
 public:
  struct Options {
    // Bases of the session configurations. The adapter sets save_sha256,
    // auto_resync_on_desync (host), player_name and kCapModhubSync (join).
    mf3::net::HostConfig host_config;
    mf3::net::ClientConfig client_config;
    // SHA-256 of the local save named `save_name`, nullopt when it is missing or unreadable.
    // Host: the hash sent in HELLO_ACCEPT and LOBBY_STATE. Join: compared with the host's hash
    // (save.match) and sent in JOIN_READY. Runs on the pump thread, without the lock.
    std::function<std::optional<mf3::core::Hash256>(const std::string& save_name)> save_sha256;
    // Monotonic clock in milliseconds; the default is std::chrono::steady_clock.
    std::function<mf3::net::TimeMs()> clock;
    // Full-save resync of the session after the hand-over (both or neither; non-owning, must
    // outlive the session): passed to the LockstepHost / LockstepClient the lobby creates.
    mf3::core::ISaveProvider* save_provider = nullptr;
    const mf3::core::ISha256* resync_sha256 = nullptr;
    // Save transfer in the lobby (D-128, D-129). Host: the source of the save it selected, built
    // when the lobby opens (empty function or nullptr result: joins are refused UNAVAILABLE).
    // Join: the sink that stores a received save. `lobby_save_sha256` checks what the host
    // reads and what the join receives. Non-owning pointers, must outlive the lobby.
    std::function<std::unique_ptr<mf3::core::ILobbySaveSource>(const std::string& save_name,
                                                               const mf3::core::Hash256& hash)>
        lobby_save_source;
    IMenuSaveSink* lobby_save_sink = nullptr;
    const mf3::core::ISha256* lobby_save_sha256 = nullptr;
    // Own pump thread (the bridge); tests set false and call pump_once().
    bool run_thread = true;
    mf3::net::TimeMs pump_interval_ms = 20;
  };

  NetMenuLobby(std::unique_ptr<ILobbyTransport> transport, Options options);
  ~NetMenuLobby() override;
  NetMenuLobby(const NetMenuLobby&) = delete;
  NetMenuLobby& operator=(const NetMenuLobby&) = delete;
  NetMenuLobby(NetMenuLobby&&) = delete;
  NetMenuLobby& operator=(NetMenuLobby&&) = delete;

  [[nodiscard]] std::optional<LobbyError> host(const HostParams& params,
                                               const mf3::core::ModSyncManifest& manifest) override;
  [[nodiscard]] std::optional<LobbyError> join(const std::string& name, const std::string& address,
                                               std::uint16_t port) override;
  void leave() override;
  void set_ready(bool ready) override;
  [[nodiscard]] std::optional<LobbyError> start() override;
  void loaded() override;
  void report_mod_status(const mf3::core::ModSyncStatus& status) override;
  [[nodiscard]] std::optional<LobbyError> fetch_save() override;
  [[nodiscard]] std::optional<LobbyError> kick(std::uint32_t id) override;
  [[nodiscard]] std::optional<LobbyError> change_save(
      const std::string& save_name, const mf3::core::ModSyncManifest& manifest) override;
  [[nodiscard]] State state() const override;

  // One step of the pump: pending connect or hash job, accept, poll, events. Thread safe.
  void pump_once(mf3::net::TimeMs now_ms);

  // The port the host listens on (0 when not hosting).
  [[nodiscard]] std::uint16_t host_port() const;

  // Hands the session over once it started (phase "started"): the adapter stops pumping it.
  // nullptr before the start, after a hand-over, or for the other role.
  [[nodiscard]] std::unique_ptr<mf3::net::LockstepHost> take_host();
  [[nodiscard]] std::unique_ptr<mf3::net::LockstepClient> take_client();
  // IMenuSessionSource: whichever of the two exists.
  [[nodiscard]] MenuSession take_started_session() override;
  [[nodiscard]] bool session_pending() const override;

 private:
  enum class Phase : std::uint8_t { Idle, Hosting, Connecting, Lobby, Loading, Started, Closed };
  enum class Role : std::uint8_t { None, Host, Join };

  struct Peer {
    std::string name;
    bool loaded = false;
    std::optional<mf3::core::ModSyncStatus> status;
  };

  // A blocking job the pump runs without the lock; `generation` drops a stale result.
  struct Job {
    enum class Kind : std::uint8_t {
      None,
      HostHash,
      Connect,
      JoinHash,
      HostChangeHash
    } kind = Kind::None;
    std::uint64_t generation = 0;
    std::string save_name;
    std::string address;
    std::uint16_t port = 0;
    mf3::core::Hash256 expected{};  // JoinHash: the host's hash
  };

  [[nodiscard]] mf3::net::TimeMs now() const;
  [[nodiscard]] bool busy() const;  // a session exists (any phase but idle and closed)
  void reset_locked();
  void close_locked(std::string code, std::string detail);
  [[nodiscard]] Job take_job_locked();
  void apply_job_locked(const Job& job, std::optional<mf3::core::Hash256> hash,
                        mf3::core::Result<std::unique_ptr<mf3::core::ITransport>> stream,
                        mf3::net::TimeMs now_ms);
  void start_host_locked(const mf3::core::Hash256& save_hash);
  void apply_save_change_locked(const std::string& save_name,
                                std::optional<mf3::core::Hash256> hash, mf3::net::TimeMs now_ms);
  void pump_host_locked(mf3::net::TimeMs now_ms);
  void pump_client_locked(mf3::net::TimeMs now_ms);
  void flush_join_marks_locked();
  void update_host_session_start_locked();
  void push_lobby_details_locked();
  // Join: requests the host's save when the local one differs or is missing (once per host save
  // unless `manual`). Returns the refusal for fetch_save().
  std::optional<LobbyError> request_save_locked(bool manual, mf3::net::TimeMs now_ms);
  void thread_main();

  std::unique_ptr<ILobbyTransport> transport_;
  Options opts_;

  mutable std::mutex mutex_;
  Phase phase_ = Phase::Idle;
  Role role_ = Role::None;
  std::uint64_t generation_ = 0;
  std::optional<LobbyError> error_;
  Job pending_job_;
  bool job_running_ = false;

  std::string self_name_;
  HostParams params_;
  std::optional<mf3::core::ModSyncManifest> manifest_;  // host: own; join: received
  std::uint32_t manifest_rev_ = 0;
  bool self_ready_ = false;
  bool self_loaded_ = false;
  bool start_requested_ = false;
  bool session_start_ = false;
  bool handed_off_ = false;

  // Host. The save source outlives the host it is attached to (declared first).
  std::unique_ptr<mf3::core::ILobbySaveSource> host_save_source_;
  std::unique_ptr<mf3::net::LockstepHost> host_;
  std::map<mf3::core::ClientId, Peer> roster_;
  mf3::core::Hash256 save_hash_{};
  // A save selected in the open lobby, applied once hashed (D-131).
  std::optional<std::string> change_save_name_;
  std::optional<mf3::core::ModSyncManifest> change_manifest_;
  std::optional<LobbyError> change_error_;

  // Join.
  std::unique_ptr<mf3::net::LockstepClient> client_;
  std::optional<mf3::core::ModSyncStatus> pending_status_;  // sent once the lobby is entered
  bool ready_sent_ = false;  // self_ready_ was sent since the last change
  std::uint32_t seen_lobby_rev_ = 0;
  std::string save_name_;                              // join: from LOBBY_STATE
  mf3::core::Hash256 host_save_hash_{};                // join: from LOBBY_STATE
  std::optional<mf3::core::Hash256> local_save_hash_;  // join: hash of the local save of that name
  bool local_hash_done_ = false;
  std::string save_stored_name_;      // join: a received save stored under another name
  bool save_auto_requested_ = false;  // join: the automatic request for this host save was made

  std::atomic<bool> stop_{false};
  std::thread thread_;
};

}  // namespace mf3::bridge
