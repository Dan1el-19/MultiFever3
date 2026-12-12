#pragma once

// The three digests of HELLO_REQ (docs/PROTOCOL.md, section 6): hook_set_sha256,
// mod_set_sha256 and save_sha256, computed on this machine. Portable (std::filesystem,
// std::thread): the SHA-256 and the file hasher come in as ports (BCrypt in the game).
//
// - hook set: the ids of the hooks that are actually installed and change what the game
//   does (the registry below; observers such as the probes and the command log are not
//   in it), plus game build and mf3 version. Two peers with different hooks do not start.
// - mod set: docs/MOD_SET.md (v2) over the packages of this machine. Which mods are ACTIVE
//   in the loaded save is not readable from the running game yet (N1): `ModSelection`
//   says what is hashed instead (all installed packages, or an explicit ordered list).
// - save: SHA-256 of the file the player loaded, streamed. The running game does not say
//   which file that is (not established), so the path comes from the config
//   (`sync_save`). No path = the save is NOT verified: the digest is all zero, and two
//   peers without a path agree on zero.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "mf3/bridge/mod_collect.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

// Process wide registry of the installed hooks that change the game (thread safe). Ids are
// stable ASCII names; calling it twice with the same id is harmless.
void note_active_hook(std::string_view id) noexcept;  // swallows allocation failures
[[nodiscard]] std::vector<std::string> active_hook_ids();
void clear_active_hooks_for_test();

struct HandshakeHashes {
  mf3::core::Hash256 hook_set{};
  mf3::core::Hash256 mod_set{};
  mf3::core::Hash256 save{};  // all zero: the save was not verified
  bool save_verified = false;
  std::size_t mod_count = 0;
  std::size_t dlc_count = 0;
  std::size_t mod_file_count = 0;
};

// What the mod set is built from.
struct ModSelection {
  enum class Kind : std::uint8_t {
    Installed,  // every installed mod, sorted by id (the default), plus the auto-activate DLC
    List,       // exactly `ids`, in this load order, plus the auto-activate DLC
  };
  Kind kind = Kind::Installed;
  std::vector<std::string> ids;
};

// `sync_mods` of the config: empty or "installed" = Installed, "none" = an empty list,
// otherwise a comma separated list of mod ids (blanks around ids are trimmed, empty items
// skipped).
[[nodiscard]] ModSelection parse_mod_selection(std::string_view value);

struct HandshakeInputs {
  std::uint32_t game_build = 0;
  std::uint32_t mf3_version = 0;
  std::vector<std::string> hook_ids;
  ModRoots roots;
  ModSelection mods;
  std::filesystem::path save_path;  // empty: not verified
};

// Computes the digests. On failure `error` says why (human readable, for the log); the
// session must not start (fail-closed). Reads and hashes files: can take seconds for
// large DLC, so the game calls it through AsyncHandshakeHashes.
[[nodiscard]] mf3::core::Result<HandshakeHashes> compute_handshake_hashes(
    const HandshakeInputs& inputs, const mf3::core::ISha256& sha, const IFileHasher& hasher,
    std::string& error);

enum class HashPollState : std::uint8_t { Pending, Ready, Failed };

struct HashPoll {
  HashPollState state = HashPollState::Pending;
  HandshakeHashes hashes;
  std::string error;
};

// The runtime asks here, once per pump, until it is Ready or Failed.
class IHandshakeHashSource {
 public:
  IHandshakeHashSource() = default;
  IHandshakeHashSource(const IHandshakeHashSource&) = delete;
  IHandshakeHashSource& operator=(const IHandshakeHashSource&) = delete;
  IHandshakeHashSource(IHandshakeHashSource&&) = delete;
  IHandshakeHashSource& operator=(IHandshakeHashSource&&) = delete;
  virtual ~IHandshakeHashSource() = default;

  [[nodiscard]] virtual HashPoll poll() = 0;
};

// Computes on a worker thread (the UI thread of the game must not read the mod folders).
// `sha` and `hasher` must outlive this object; the destructor joins the thread.
class AsyncHandshakeHashes final : public IHandshakeHashSource {
 public:
  AsyncHandshakeHashes(HandshakeInputs inputs, const mf3::core::ISha256& sha,
                       const IFileHasher& hasher);
  ~AsyncHandshakeHashes() override;

  [[nodiscard]] HashPoll poll() override;

 private:
  void run(const HandshakeInputs& inputs, const mf3::core::ISha256& sha, const IFileHasher& hasher);

  std::mutex mutex_;
  HashPoll result_;
  std::thread worker_;
};

// A source that is already decided (tests, and sessions that skip the check).
class FixedHandshakeHashes final : public IHandshakeHashSource {
 public:
  explicit FixedHandshakeHashes(HashPoll poll) : poll_(std::move(poll)) {}
  [[nodiscard]] HashPoll poll() override { return poll_; }

 private:
  HashPoll poll_;
};

// Hex of the first `bytes` bytes of a digest, for the log.
[[nodiscard]] std::string short_hex(const mf3::core::Hash256& hash, std::size_t bytes = 6);

}  // namespace mf3::bridge
