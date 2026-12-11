#pragma once

// The hand-over of a session started in the main-menu lobby to the in-game runtime (D-127).
//
// The lobby (NetMenuLobby) creates the LockstepHost or LockstepClient in the menu, runs the
// handshake, the mod check and the start barrier, and keeps pumping the session until the world is
// running. SyncRuntime in `sync=menu` asks for it once the world runs and from then on drives it
// exactly like a `sync=host` / `sync=join` session. Portable, no game headers.

#include <memory>

#include "mf3/net/session.hpp"

namespace mf3::bridge {

// At most one of the two is set.
struct MenuSession {
  std::unique_ptr<mf3::net::LockstepHost> host;
  std::unique_ptr<mf3::net::LockstepClient> client;

  [[nodiscard]] bool empty() const noexcept { return !host && !client; }
};

class IMenuSessionSource {
 public:
  IMenuSessionSource() = default;
  IMenuSessionSource(const IMenuSessionSource&) = delete;
  IMenuSessionSource& operator=(const IMenuSessionSource&) = delete;
  IMenuSessionSource(IMenuSessionSource&&) = delete;
  IMenuSessionSource& operator=(IMenuSessionSource&&) = delete;
  virtual ~IMenuSessionSource() = default;

  // The session of the lobby once it reached `session_start`, at most once per lobby session;
  // empty before that, after the hand-over and without a lobby. Never blocks. After the hand-over
  // the lobby no longer touches the session: the caller pumps it.
  [[nodiscard]] virtual MenuSession take_started_session() = 0;
  // True while a start is under way that has not been handed over yet (the players load the
  // world, or the session started and waits for take_started_session()). A world found then is
  // the world of the coming session, not a single-player one.
  [[nodiscard]] virtual bool session_pending() const = 0;
};

}  // namespace mf3::bridge
