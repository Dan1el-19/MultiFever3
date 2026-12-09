#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/core/hash.hpp"
#include "mf3/core/net/frame.hpp"
#include "mf3/core/net/protocol.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

struct HostHandshakeConfig {
  std::uint32_t game_build = 0;
  Hash256 hook_set_sha256{};
  Hash256 mod_set_sha256{};
  Hash256 save_sha256{};
  std::uint32_t max_clients = 0;
  bool fail_closed = false;          // host's own hooks failed validation
  bool session_in_progress = false;  // session already advanced past start_tick (no hot-join in v1)
  bool lobby_available = false;      // the host has a mod manifest (lobby phase, docs/MOD_SYNC.md)
  bool lobby_closed = false;         // the host already called lobby_start()
};

enum class FirstFrameAction : std::uint8_t {
  Proceed,              // HELLO_REQ with the host's proto_ver: decode and check_hello()
  RejectProtoMismatch,  // HELLO_REQ with another proto_ver: reply HELLO_REJECT, close
  Close,                // anything else: close without replying
};

// Decides what to do with the first frame of a new connection (header only;
// the decoder already verified magic, flags, type and the pre-handshake limit).
[[nodiscard]] FirstFrameAction classify_first_frame(const FrameHeader& h) noexcept;

// Validates a decoded HELLO_REQ: the reject reason, or nullopt to accept.
// Order of checks: fail-closed, malformed name, session in progress, server full
// (clamped to kMaxPeersInHello for 4 KiB pre-handshake), game build, hook set,
// mod set, save hash. Unknown client_caps bits are ignored.
// A client that sets kCapModhubSync (lobby phase) is checked up to the hook set and then
// accepted: its mod set and save hashes are informational (the host's manifest and JOIN_READY
// replace them). Such a client is rejected with FailClosed when the host has no manifest
// (lobby_available) and with SessionInProgress after lobby_start() (lobby_closed).
[[nodiscard]] std::optional<RejectReason> check_hello(const HelloReq& req,
                                                      const HostHandshakeConfig& cfg,
                                                      std::uint32_t connected_clients);

// A HELLO_REJECT whose frame header carries another proto_ver means the host
// speaks a different protocol, whatever reason code its payload holds.
[[nodiscard]] RejectReason effective_reject_reason(const FrameHeader& h,
                                                   const HelloReject& reject) noexcept;

// Canonical byte strings that are hashed into the handshake digests. The hash
// itself is computed through ISha256 (BCrypt in game_bridge/).
// Hook set v1: build, mf3 version, sorted hook ids. Duplicate ids are BadValue.
[[nodiscard]] Result<Bytes> canonical_hook_set(std::uint32_t game_build, std::uint32_t mf3_version,
                                               std::span<const std::string> hook_ids);

struct ModFileEntry {
  std::string path;  // relative, '/' separators, UTF-8
  std::uint64_t size = 0;
  Hash256 content_sha256{};
};

// Mod set v1: entries sorted bytewise by path. Duplicate paths are BadValue.
[[nodiscard]] Result<Bytes> canonical_mod_set(std::span<const ModFileEntry> files);

[[nodiscard]] Result<Hash256> hook_set_hash(const ISha256& sha, std::uint32_t game_build,
                                            std::uint32_t mf3_version,
                                            std::span<const std::string> hook_ids);
[[nodiscard]] Result<Hash256> mod_set_hash(const ISha256& sha, std::span<const ModFileEntry> files);

}  // namespace mf3::core
