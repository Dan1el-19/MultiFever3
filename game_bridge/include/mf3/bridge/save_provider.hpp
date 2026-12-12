#pragma once

// Game-bridge implementation of mf3::core::ISaveProvider for v1 full-save resync
// (docs/SAVE_PROVIDER.md, PR 16 including B1 host reload before SESSION_START).
//
// Portable C++23: disk I/O, non-blocking background streaming SHA-256 verification,
// atomic staging (.sav.tmp -> .sav), RAII snapshot cleanup across concurrent readers,
// and the SaveBridgeChannel IPC state machine are tested on every CI platform.
// On Windows, game_bridge/src/resync_bridge.cpp wires this to BcryptSha256,
// set_reseed_world_nonce, %APPDATA%\Transport Fever 3\save, and the os.getenv IPC hook.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "mf3/core/hash.hpp"
#include "mf3/core/sync/save_provider.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

struct WorldStateProof {
  std::int64_t world_entity = -1;
  std::int64_t update_count = -1;
  std::int64_t tick_count = -1;

  [[nodiscard]] bool valid() const noexcept {
    return world_entity >= 0 && update_count >= 0 && tick_count >= 0;
  }

  friend bool operator==(const WorldStateProof&, const WorldStateProof&) = default;
};

// Result of opening a file for reading, with the OS error code when it fails (Win32
// GetLastError() on Windows, errno elsewhere). std::ifstream hides the code; 32 = sharing
// violation (the game still holds the file), 2 = file not found.
struct FileOpenProbe {
  bool ok = false;
  std::uint32_t os_error = 0;
};
[[nodiscard]] FileOpenProbe probe_open_for_read(const std::filesystem::path& path) noexcept;

// "exists=1 size=<bytes>" or "exists=0" (log helper; never throws).
[[nodiscard]] std::string describe_file(const std::filesystem::path& path) noexcept;

// Makes free text safe for one log line: control characters and spaces become '_', capped at
// `max_chars` (default 200).
[[nodiscard]] std::string sanitize_log_detail(std::string_view text,
                                              std::size_t max_chars = 200) noexcept;

// Extra fields of a "resync provider: <op> FAILED" log line (all optional).
struct ResyncFailNote {
  std::string detail;
  std::string path;  // file name only, no directory
  std::optional<std::uint32_t> os_error;
  bool has_size = false;
  std::uint64_t declared = 0;
  std::uint64_t read = 0;

  ResyncFailNote() = default;
  ResyncFailNote(std::string detail_text, std::string file_name = {},  // NOLINT: implicit by design
                 std::optional<std::uint32_t> os_code = std::nullopt)
      : detail(std::move(detail_text)), path(std::move(file_name)), os_error(os_code) {}
  ResyncFailNote& with_size(std::uint64_t declared_bytes, std::uint64_t read_bytes) {
    has_size = true;
    declared = declared_bytes;
    read = read_bytes;
    return *this;
  }
};

struct ResyncControlHandlers {
  std::function<std::string(std::string_view reason)> on_trigger;
  std::function<std::string()> on_status;
  std::function<std::string()> on_force_desync;
};

struct SaveRequest {
  std::uint64_t transfer_id = 0;
  std::string save_name;            // ASCII stem (mf3_resync_<pid>_<tid>)
  std::filesystem::path save_path;  // expected .sav path on disk
  mf3::core::Tick suggested_tick = 0;
  mf3::core::WorldNonce new_nonce = 0;
};

struct LoadRequest {
  std::uint64_t transfer_id = 0;
  std::string save_name;            // ASCII stem
  std::filesystem::path save_path;  // staged .sav path on disk
  mf3::core::SaveMetadata meta{};
  mf3::core::WorldNonce new_nonce = 0;
  bool is_host = false;
  // When set (e.g. automatically from the host's saved world state on B1 reload), resync.loaded
  // must report a live GameTime.updateCount in [expected, expected + max_update_count_ahead].
  std::optional<std::int64_t> expected_update_count = std::nullopt;
  std::int64_t max_update_count_ahead = 200;
};

enum class GameOpState : std::uint8_t {
  Pending = 0,
  Succeeded = 1,
  Failed = 2,
};

// Thin non-blocking interface to the game's save/load facility (app.saveGame / app.loadGame
// in GUI Lua state via SaveBridgeChannel, or a fake in tests).
class IGameSaveDriver {
 public:
  IGameSaveDriver() = default;
  IGameSaveDriver(const IGameSaveDriver&) = delete;
  IGameSaveDriver& operator=(const IGameSaveDriver&) = delete;
  IGameSaveDriver(IGameSaveDriver&&) = delete;
  IGameSaveDriver& operator=(IGameSaveDriver&&) = delete;
  virtual ~IGameSaveDriver() = default;

  [[nodiscard]] virtual mf3::core::Result<void> start_save(const SaveRequest& req) = 0;
  [[nodiscard]] virtual mf3::core::Result<GameOpState> poll_save(std::uint64_t transfer_id) = 0;
  virtual void cancel_save(std::uint64_t transfer_id) noexcept = 0;

  [[nodiscard]] virtual mf3::core::Result<void> start_load(const LoadRequest& req) = 0;
  [[nodiscard]] virtual mf3::core::Result<GameOpState> poll_load(std::uint64_t transfer_id) = 0;
  virtual void cancel_load(std::uint64_t transfer_id) noexcept = 0;

  // Optional world-state proof captured when `transfer_id` finished saving (used for B1 host
  // reload verification).
  [[nodiscard]] virtual std::optional<WorldStateProof> saved_world_state(
      std::uint64_t /*transfer_id*/) const noexcept {
    return std::nullopt;
  }

  // Detail text of the last failed save/load reported by the game side ("" if none). Diagnostics
  // only.
  [[nodiscard]] virtual std::string last_error_detail(std::uint64_t /*transfer_id*/) const {
    return {};
  }
};

struct SaveProviderConfig {
  // Directory where TF3 saves live (%APPDATA%\Transport Fever 3\save on Windows GOG).
  // Temporary .sav.tmp files are placed in the same directory so rename to .sav is atomic.
  std::filesystem::path save_dir;
  std::uint32_t process_id = 0;
  std::uint64_t max_save_bytes = std::uint64_t{512} * 1024 * 1024;
  // Invoked right before host or client starts loading the resync save (wires to
  // set_reseed_world_nonce in production).
  std::function<void(mf3::core::WorldNonce)> on_world_nonce;
  // Optional tick resolver for SaveMetadata::start_tick; defaults to suggested_tick.
  std::function<mf3::core::Tick(mf3::core::Tick)> resolve_start_tick;
  std::function<void(std::string_view)> log;
  // resync_debug=1: a snapshot whose capture failed or never finished is NOT deleted on
  // release_snapshot (evidence for diagnosis). Default: deleted.
  bool keep_snapshot_on_failure = false;
};

class GameSaveProvider final : public mf3::core::ISaveProvider {
 public:
  static constexpr std::size_t kHashChunkBytes = std::size_t{1} << 20;

  // `sha256` and `driver` must outlive this provider (docs/SAVE_PROVIDER.md §2 pkt 7).
  GameSaveProvider(const mf3::core::ISha256& sha256, IGameSaveDriver& driver,
                   SaveProviderConfig config);
  ~GameSaveProvider() override;

  [[nodiscard]] mf3::core::Result<void> begin_capture(std::uint64_t transfer_id,
                                                      mf3::core::Tick suggested_tick,
                                                      mf3::core::WorldNonce new_nonce) override;

  [[nodiscard]] mf3::core::Result<std::optional<mf3::core::SaveMetadata>> poll_capture(
      std::uint64_t transfer_id) override;

  // B1: host reloads its own captured save before SESSION_START.
  [[nodiscard]] mf3::core::Result<void> begin_host_load(std::uint64_t transfer_id,
                                                        const mf3::core::SaveMetadata& meta,
                                                        mf3::core::WorldNonce new_nonce) override;

  [[nodiscard]] mf3::core::Result<std::optional<mf3::core::Hash256>> poll_host_load(
      std::uint64_t transfer_id, const mf3::core::SaveMetadata& meta) override;

  [[nodiscard]] mf3::core::Result<std::unique_ptr<mf3::core::ISaveReader>> open_reader(
      std::uint64_t transfer_id) override;

  void release_snapshot(std::uint64_t transfer_id) noexcept override;

  [[nodiscard]] mf3::core::Result<std::unique_ptr<mf3::core::ISaveWriter>> begin_receive(
      std::uint64_t transfer_id, const mf3::core::SaveMetadata& expected_meta,
      mf3::core::WorldNonce new_nonce) override;

  [[nodiscard]] std::size_t active_snapshot_count() const noexcept;

 private:
  struct SnapshotFile;
  struct HashJob;
  class HashWorker;
  class FileSaveReader;
  class FileSaveWriter;

  enum class CaptureStage : std::uint8_t {
    Saving,
    Hashing,
    Ready,
    HostLoading,
    HostVerifying,
    Failed,
  };

  struct CaptureEntry {
    std::uint64_t transfer_id = 0;
    mf3::core::Tick start_tick = 0;
    mf3::core::WorldNonce new_nonce = 0;
    std::string save_name;
    std::shared_ptr<SnapshotFile> snapshot;
    CaptureStage stage = CaptureStage::Saving;
    mf3::core::SaveMetadata meta;
    mf3::core::SaveMetadata load_meta;
    std::shared_ptr<HashJob> hash_job;
    std::shared_ptr<HashJob> host_verify_job;
    mf3::core::Errc failure = mf3::core::Errc::BadValue;
    bool failed = false;
    bool verify_logged = false;
    // Start of the game operation in progress (save, then host load), for log timings.
    std::chrono::steady_clock::time_point op_started;
  };

  [[nodiscard]] static const char* stage_name(CaptureStage stage) noexcept;
  [[nodiscard]] bool has_active_game_op_locked() const noexcept;
  void say(std::string_view line) const noexcept;
  void log_failure(std::string_view op, std::uint64_t transfer_id, std::string_view stage,
                   mf3::core::Errc err, const ResyncFailNote& note = {}) const noexcept;

  const mf3::core::ISha256& sha256_;
  IGameSaveDriver& driver_;
  SaveProviderConfig cfg_;
  std::shared_ptr<HashWorker> worker_;

  mutable std::mutex mutex_;
  std::map<std::uint64_t, CaptureEntry> captures_;
};

// Thread-safe IPC state machine implementing IGameSaveDriver for the TF3 Lua resync mod
// (mod/mf3_resync/). Protocol over the shared LuaIpcDispatcher ("resync." route prefix):
//   "resync.hello"
//       -> "OK:<gen>"
//       -> "OK:<gen>:CONFIRM:<tid>:<load_nonce>:<name>" (when an invoked load awaits world proof)
//   "resync.poll:<gen>"  (must match C++'s current generation)
//       -> "NONE" | "SAVE:<tid>:<name>" | "LOAD:<tid>:<name>:<host|client>:<load_nonce>" |
//          "CANCEL:<tid>"
//   "resync.load_begin:<tid>:<load_nonce>:<gen>"
//       -> "OK" (required before app.loadGame; validates C++-issued nonce and generation)
//   "resync.loaded:<tid>:<load_nonce>:<gen>:<world_entity>:<update_count>:<tick_count>"
//       -> "OK" (the ONLY path that marks LOAD Succeeded; verifies C++ nonce, new generation,
//          live world entity >= 0, GameTime counters >= 0, and expected/engine updateCount)
//   "resync.done:<tid>:save:ok[:<world_entity>:<update_count>:<tick_count>]" -> "OK"
//   "resync.done:<tid>:<save|load>:err[:<msg>]"                               -> "OK"
//
// Neither start_save nor start_load can overwrite an in-progress (Pending) operation: both
// return Errc::OutOfOrder until the active operation completes or is cancelled.
struct SaveBridgeChannelConfig {
  // Optional engine-side GameTime.updateCount reader (wired to published_update_count on Windows).
  // When it returns a value during resync.loaded, C++ cross-checks Lua's reported update_count.
  std::function<std::optional<std::int64_t>()> read_engine_update_count;
  // Optional process-wide fail-closed block reason (host_join_block_reason on Windows).
  // Surfaced through `resync.status` when no SyncRuntime is running.
  std::function<std::optional<std::string>()> read_fail_closed_reason;
};

struct SaveBridgeStats {
  std::uint64_t lua_hellos = 0;
  std::uint64_t lua_polls = 0;
  std::uint64_t saves_started = 0;
  std::uint64_t saves_succeeded = 0;
  std::uint64_t saves_failed = 0;
  std::uint64_t loads_started = 0;
  std::uint64_t loads_succeeded = 0;
  std::uint64_t loads_failed = 0;
};

class SaveBridgeChannel final : public IGameSaveDriver {
 public:
  explicit SaveBridgeChannel(SaveBridgeChannelConfig config = {});

  [[nodiscard]] mf3::core::Result<void> start_save(const SaveRequest& req) override;
  [[nodiscard]] mf3::core::Result<GameOpState> poll_save(std::uint64_t transfer_id) override;
  void cancel_save(std::uint64_t transfer_id) noexcept override;

  [[nodiscard]] mf3::core::Result<void> start_load(const LoadRequest& req) override;
  [[nodiscard]] mf3::core::Result<GameOpState> poll_load(std::uint64_t transfer_id) override;
  void cancel_load(std::uint64_t transfer_id) noexcept override;

  [[nodiscard]] std::optional<WorldStateProof> saved_world_state(
      std::uint64_t transfer_id) const noexcept override;
  [[nodiscard]] std::optional<WorldStateProof> last_loaded_world_state() const noexcept;

  void set_control_handlers(ResyncControlHandlers handlers) noexcept;
  void clear_control_handlers() noexcept;

  // Handles one unwrapped body starting with "resync.". Thread-safe, never throws.
  [[nodiscard]] std::string handle_ipc(std::string_view body) noexcept;

 private:
  // Guards control_handlers_ and is held while a handler runs, so that a handler cannot run
  // after clear_control_handlers() returned.
  std::mutex control_mutex_;
  ResyncControlHandlers control_handlers_;

 public:
  [[nodiscard]] SaveBridgeStats stats() const noexcept;
  [[nodiscard]] std::uint64_t lua_generation() const noexcept;
  // Detail of the last failure, whatever transfer it belonged to (tests, status).
  [[nodiscard]] std::string last_error_detail() const;
  // Detail only if the last failure belonged to `transfer_id`, else "" (no stale text).
  [[nodiscard]] std::string last_error_detail(std::uint64_t transfer_id) const override;

 private:
  struct PendingSave {
    std::uint64_t transfer_id = 0;
    std::string save_name;
    bool dispatched = false;
    GameOpState state = GameOpState::Pending;
  };

  struct PendingLoad {
    std::uint64_t transfer_id = 0;
    std::string save_name;
    bool is_host = false;
    std::uint64_t load_nonce = 0;
    bool dispatched = false;
    bool load_invoked = false;
    std::uint64_t dispatch_gen = 0;
    std::optional<std::int64_t> expected_update_count = std::nullopt;
    std::int64_t max_update_count_ahead = 200;
    GameOpState state = GameOpState::Pending;
  };

  [[nodiscard]] bool has_pending_op_locked() const noexcept;
  [[nodiscard]] std::uint64_t issue_load_nonce_locked(std::uint64_t transfer_id) noexcept;

  SaveBridgeChannelConfig cfg_;
  mutable std::mutex mutex_;
  std::uint64_t lua_generation_ = 0;
  std::uint64_t next_load_nonce_seq_ = 1;
  std::optional<PendingSave> active_save_;
  std::optional<PendingLoad> active_load_;
  std::optional<std::uint64_t> pending_cancel_;
  std::optional<std::pair<std::uint64_t, WorldStateProof>> last_saved_world_;
  std::optional<WorldStateProof> last_loaded_world_;
  std::string last_error_detail_;
  std::uint64_t last_error_tid_ = 0;
  SaveBridgeStats stats_;
};

}  // namespace mf3::bridge
