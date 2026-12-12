#include "mf3/sync/lua_replay.hpp"

#include <utility>

#include "mf3/core/cmd/api_cmd.hpp"

namespace mf3::sync {

mf3::core::Result<void> HybridCommandExecutor::execute(const mf3::core::BundleCmd& cmd,
                                                       const ExecContext& ctx) {
  using mf3::core::CmdKind;
  using mf3::core::Errc;
  using mf3::core::fail;

  if (ctx.local && ctx.local_token != 0) {
    const auto res = local_executor_.execute(cmd, ctx);
    if (res) {
      ++local_executed_;
    }
    return res;
  }

  if (remote_queue_ == nullptr || cmd.cmd_kind != CmdKind::ApiCmd) {
    ++remote_refused_;
    return fail(Errc::BadValue);
  }

  const auto header = mf3::core::parse_api_cmd_header(cmd.cmd_data);
  if (!header) {
    ++remote_refused_;
    return fail(header.error());
  }

  ReplayJob job;
  job.tick = ctx.tick;
  job.client_id = cmd.client_id;
  job.client_seq = cmd.client_seq;
  job.acting_company_id = cmd.acting_company_id;
  job.cmd_type_id = header->type_id;
  job.cmd_data = cmd.cmd_data;

  const auto enqueued = remote_queue_->enqueue_replay(std::move(job));
  if (!enqueued) {
    ++remote_refused_;
    return fail(enqueued.error());
  }
  ++remote_enqueued_;
  return {};
}

}  // namespace mf3::sync
