#pragma once

// Hybrid command execution for the C++ <-> Lua command bridge (docs/SYNC_DESIGN.md §11):
//  - Local commands captured with a deferred native handle (`ctx.local && ctx.local_token != 0`)
//    release through the local executor (preserving sender UI callbacks, D-42).
//  - Remote CmdKind::ApiCmd commands (and local flight-log replays with `local_token == 0`)
//    are validated against the canonical ApiCmd header and enqueued into IRemoteCommandQueue
//    so mod/mf3_bridge replays them via mod/mf3_codec.
//  - Everything else (NativeCmd without local token, invalid header, missing/full queue)
//    fails closed with an Errc so SyncDriver folds the failure into kLaneExecDigest.

#include <cstdint>
#include <string>

#include "mf3/core/types.hpp"
#include "mf3/sync/ports.hpp"

namespace mf3::sync {

struct ReplayJob {
  std::uint64_t job_id = 0;
  mf3::core::Tick tick = 0;
  mf3::core::ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  std::uint32_t acting_company_id = 0;
  std::uint16_t cmd_type_id = 0;
  mf3::core::Bytes cmd_data;
};

struct ReplayOutcome {
  std::uint64_t job_id = 0;
  mf3::core::Tick tick = 0;
  mf3::core::ClientId client_id = 0;
  std::uint64_t client_seq = 0;
  std::uint16_t cmd_type_id = 0;
  bool ok = false;
  std::string detail;
};

class IRemoteCommandQueue {
 public:
  virtual ~IRemoteCommandQueue() = default;

  // Enqueues a validated ApiCmd payload for Lua-side replay and returns its job_id.
  [[nodiscard]] virtual mf3::core::Result<std::uint64_t> enqueue_replay(ReplayJob job) = 0;
};

class HybridCommandExecutor final : public ICommandExecutor {
 public:
  HybridCommandExecutor(ICommandExecutor& local_executor,
                        IRemoteCommandQueue* remote_queue) noexcept
      : local_executor_(local_executor), remote_queue_(remote_queue) {}

  [[nodiscard]] mf3::core::Result<void> execute(const mf3::core::BundleCmd& cmd,
                                                const ExecContext& ctx) override;

  [[nodiscard]] std::uint64_t local_executed() const noexcept { return local_executed_; }
  [[nodiscard]] std::uint64_t remote_enqueued() const noexcept { return remote_enqueued_; }
  [[nodiscard]] std::uint64_t remote_refused() const noexcept { return remote_refused_; }

 private:
  ICommandExecutor& local_executor_;
  IRemoteCommandQueue* remote_queue_ = nullptr;
  std::uint64_t local_executed_ = 0;
  std::uint64_t remote_enqueued_ = 0;
  std::uint64_t remote_refused_ = 0;
};

}  // namespace mf3::sync
