#include "mf3/bridge/lua_bridge.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <memory>
#include <utility>

#include "mf3/core/cmd/api_cmd.hpp"
#include "mf3/sync/command_gate.hpp"

namespace mf3::bridge {
namespace {

template <class UInt>
std::optional<UInt> parse_uint(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  for (const char ch : text) {
    if (ch < '0' || ch > '9') {
      return std::nullopt;
    }
  }
  UInt value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto res = std::from_chars(begin, end, value, 10);
  if (res.ec != std::errc{} || res.ptr != end) {
    return std::nullopt;
  }
  return value;
}

bool is_valid_fingerprint(std::string_view fp) noexcept {
  if (fp.empty() || fp.size() > 64U) {
    return false;
  }
  for (const char ch : fp) {
    const bool hex =
        (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    if (!hex) {
      return false;
    }
  }
  return true;
}

std::uint64_t steady_now_ms() noexcept {
  const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  return ms > 0 ? static_cast<std::uint64_t>(ms) : 0U;
}

// FNV-1a 64: a cheap fingerprint of a staged payload, only to show in the log that the payload
// taken by Add is the one that was staged. Not a hash for any security purpose.
std::uint64_t fingerprint_of(const core::Bytes& bytes) noexcept {
  std::uint64_t h = 0xcbf29ce484222325ULL;
  for (const auto b : bytes) {
    h ^= static_cast<std::uint64_t>(b);
    h *= 0x100000001b3ULL;
  }
  return h;
}

std::string ack_reply_for(AckStatus status) {
  switch (status) {
    case AckStatus::Ok:
      return "OK";
    case AckStatus::TimedOut:
      return "ERR:timed_out";
    case AckStatus::NotFound:
      return "ERR:not_found";
  }
  return "ERR:not_found";
}

std::optional<std::uint64_t> parse_hex16(std::string_view text) noexcept {
  if (text.size() != 16U) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  const auto res = std::from_chars(text.data(), text.data() + text.size(), value, 16);
  if (res.ec != std::errc{} || res.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

// <epoch>:<money>:<edges>:<nodes>:<accounts>:<edge_count>:<node_count>
std::optional<mf3::sync::WorldReport> parse_world_report(std::string_view rest) noexcept {
  std::array<std::string_view, 7> field{};
  for (std::size_t i = 0; i < field.size(); ++i) {
    const std::size_t sep = rest.find(':');
    if (i + 1U < field.size()) {
      if (sep == std::string_view::npos) {
        return std::nullopt;
      }
      field[i] = rest.substr(0, sep);
      rest.remove_prefix(sep + 1U);
    } else {
      if (sep != std::string_view::npos) {
        return std::nullopt;
      }
      field[i] = rest;
    }
  }
  const auto epoch = parse_uint<std::uint64_t>(field[0]);
  const auto money = parse_hex16(field[1]);
  const auto edges = parse_hex16(field[2]);
  const auto nodes = parse_hex16(field[3]);
  const auto accounts = parse_uint<std::uint32_t>(field[4]);
  const auto edge_count = parse_uint<std::uint32_t>(field[5]);
  const auto node_count = parse_uint<std::uint32_t>(field[6]);
  if (!epoch || !money || !edges || !nodes || !accounts || !edge_count || !node_count) {
    return std::nullopt;
  }
  return mf3::sync::WorldReport{.epoch = *epoch,
                                .money = *money,
                                .edges = *edges,
                                .nodes = *nodes,
                                .accounts = *accounts,
                                .edge_count = *edge_count,
                                .node_count = *node_count};
}

thread_local std::vector<std::unique_ptr<mf3::sync::ReplayScope>> t_replay_scopes;

}  // namespace

LuaBridge::LuaBridge(LuaBridgeConfig config, ClockFn clock)
    : cfg_(config),
      clock_(std::move(clock)),
      world_book_(
          [this]() {
            // Called by the book without its own lock held (world_sums.cpp), so taking mutex_
            // here cannot invert the order with the calls the bridge makes into the book.
            const std::lock_guard lock(mutex_);
            return mf3::sync::WorldSettle{.paused = paused_.load(std::memory_order_acquire),
                                          .queue_idle = pending_.empty() && in_flight_.empty(),
                                          .now = now_ms()};
          },
          cfg_.world_settle_ms),
      auto_mailbox_(config.auto_jobs) {}

std::uint64_t LuaBridge::now_ms() const noexcept {
  if (clock_) {
    try {
      return clock_();
    } catch (...) {  // NOLINT: fall back to monotonic clock
    }
  }
  return steady_now_ms();
}

void LuaBridge::record_timed_out_id_locked(std::uint64_t job_id) {
  if (cfg_.max_timed_out_ids == 0) {
    return;
  }
  while (timed_out_order_.size() >= cfg_.max_timed_out_ids) {
    const std::uint64_t oldest = timed_out_order_.front();
    timed_out_order_.pop_front();
    timed_out_ids_.erase(oldest);
  }
  timed_out_order_.push_back(job_id);
  timed_out_ids_.insert(job_id);
}

std::size_t LuaBridge::reap_timed_out_locked(std::uint64_t now) {
  if (cfg_.in_flight_timeout_ms == 0 || in_flight_.empty()) {
    return 0;
  }
  std::size_t evicted = 0;
  for (auto it = in_flight_.begin(); it != in_flight_.end();) {
    const std::uint64_t dispatched_at = it->second.dispatched_at_ms;
    if (now >= dispatched_at && (now - dispatched_at) >= cfg_.in_flight_timeout_ms) {
      const mf3::sync::ReplayJob job = std::move(it->second.job);
      it = in_flight_.erase(it);
      world_book_.note_activity(now);
      ++replayed_timeout_;
      ++replayed_fail_;
      record_timed_out_id_locked(job.job_id);
      if (outcomes_.size() < cfg_.max_outcomes) {
        outcomes_.push_back(mf3::sync::ReplayOutcome{
            .job_id = job.job_id,
            .tick = job.tick,
            .client_id = job.client_id,
            .client_seq = job.client_seq,
            .cmd_type_id = job.cmd_type_id,
            .ok = false,
            .detail = "ack_timeout",
        });
      }
      ++evicted;
    } else {
      ++it;
    }
  }
  return evicted;
}

core::Result<void> LuaBridge::stage_cmd(std::uint32_t thread_id, std::uint16_t type_id,
                                        core::Bytes payload) {
  const auto header = core::parse_api_cmd_header(payload);
  if (!header) {
    return core::fail(header.error());
  }
  if (header->type_id != type_id) {
    return core::fail(core::Errc::BadValue);
  }
  const std::uint64_t now = now_ms();
  const std::lock_guard lock(mutex_);
  if (cfg_.stage_match == StageMatch::Latest) {
    // Threads that stopped calling would otherwise fill the table for good.
    purge_expired_stages_locked(now, thread_id);
  }
  if (!staged_.contains(thread_id) && staged_.size() >= cfg_.max_staged_threads) {
    return core::fail(core::Errc::TooLarge);
  }
  const std::uint64_t fp = fingerprint_of(payload);
  staged_[thread_id] = StagedCommand{.type_id = type_id,
                                     .payload = std::move(payload),
                                     .seq = ++stage_seq_,
                                     .staged_at_ms = now,
                                     .fingerprint = fp};
  ++staged_count_;
  last_staged_thread_ = thread_id;
  last_staged_fingerprint_ = fp;
  return {};
}

core::Result<void> LuaBridge::stage_preview(std::uint32_t thread_id, std::uint16_t type_id,
                                            core::Bytes payload) {
  const auto header = core::parse_api_cmd_header(payload);
  if (!header) {
    return core::fail(header.error());
  }
  if (header->type_id != type_id) {
    return core::fail(core::Errc::BadValue);
  }
  const std::uint64_t now = now_ms();
  const std::lock_guard lock(mutex_);
  if (cfg_.stage_match == StageMatch::Latest) {
    purge_expired_stages_locked(now, thread_id);
  }
  if (!previews_.contains(thread_id) && previews_.size() >= cfg_.max_staged_threads) {
    return core::fail(core::Errc::TooLarge);
  }
  const std::uint64_t fp = fingerprint_of(payload);
  previews_[thread_id] = StagedCommand{.type_id = type_id,
                                       .payload = std::move(payload),
                                       .seq = ++stage_seq_,
                                       .staged_at_ms = now,
                                       .fingerprint = fp};
  ++preview_count_;
  return {};
}

void LuaBridge::purge_expired_stages_locked(std::uint64_t now, std::uint32_t keep_thread) {
  for (auto it = staged_.begin(); it != staged_.end();) {
    const StagedCommand& e = it->second;
    if (it->first != keep_thread && now >= e.staged_at_ms &&
        (now - e.staged_at_ms) > cfg_.stage_ttl_ms) {
      it = staged_.erase(it);
      ++stage_expired_;
    } else {
      ++it;
    }
  }
  for (auto it = previews_.begin(); it != previews_.end();) {
    const StagedCommand& e = it->second;
    if (it->first != keep_thread && now >= e.staged_at_ms &&
        (now - e.staged_at_ms) > cfg_.stage_ttl_ms) {
      it = previews_.erase(it);
    } else {
      ++it;
    }
  }
}

std::optional<core::Bytes> LuaBridge::take_staged_cmd(std::uint32_t thread_id,
                                                      std::uint16_t expected_type_id) {
  const std::uint64_t now = cfg_.stage_match == StageMatch::Latest ? now_ms() : 0U;
  const std::lock_guard lock(mutex_);
  const auto it = staged_.find(thread_id);
  if (it != staged_.end()) {
    StagedCommand entry = std::move(it->second);
    staged_.erase(it);
    if (entry.type_id == expected_type_id) {
      if (const auto pit = previews_.find(thread_id);
          pit != previews_.end() && pit->second.type_id == expected_type_id) {
        previews_.erase(pit);
      }
      ++stage_consumed_;
      last_taken_thread_ = thread_id;
      last_taken_from_thread_ = thread_id;
      last_taken_fingerprint_ = entry.fingerprint;
      return std::move(entry.payload);
    }
    ++stage_mismatches_;
  }
  if (const auto pit = previews_.find(thread_id); pit != previews_.end()) {
    StagedCommand entry = std::move(pit->second);
    previews_.erase(pit);
    if (entry.type_id == expected_type_id) {
      ++staged_count_;
      ++stage_consumed_;
      last_staged_thread_ = thread_id;
      last_staged_fingerprint_ = entry.fingerprint;
      last_taken_thread_ = thread_id;
      last_taken_from_thread_ = thread_id;
      last_taken_fingerprint_ = entry.fingerprint;
      return std::move(entry.payload);
    }
  }
  if (cfg_.stage_match == StageMatch::Latest) {
    purge_expired_stages_locked(now, thread_id);
    auto best = staged_.end();
    for (auto cand = staged_.begin(); cand != staged_.end(); ++cand) {
      if (cand->second.type_id != expected_type_id) {
        continue;
      }
      if (best == staged_.end() || cand->second.seq > best->second.seq) {
        best = cand;
      }
    }
    if (best != staged_.end()) {
      const std::uint32_t from = best->first;
      StagedCommand entry = std::move(best->second);
      staged_.erase(best);
      // Older stages of the same type (other threads) are previews that this one replaced;
      // left alone they would be taken by the next, unrelated Add of that type.
      for (auto old = staged_.begin(); old != staged_.end();) {
        old = (old->second.type_id == expected_type_id && old->second.seq < entry.seq)
                  ? staged_.erase(old)
                  : std::next(old);
      }
      for (auto old = previews_.begin(); old != previews_.end();) {
        old = (old->second.type_id == expected_type_id && old->second.seq <= entry.seq)
                  ? previews_.erase(old)
                  : std::next(old);
      }
      ++stage_consumed_;
      ++stage_cross_thread_;
      last_taken_thread_ = thread_id;
      last_taken_from_thread_ = from;
      last_taken_fingerprint_ = entry.fingerprint;
      return std::move(entry.payload);
    }
    auto pbest = previews_.end();
    for (auto cand = previews_.begin(); cand != previews_.end(); ++cand) {
      if (cand->second.type_id != expected_type_id) {
        continue;
      }
      if (pbest == previews_.end() || cand->second.seq > pbest->second.seq) {
        pbest = cand;
      }
    }
    if (pbest != previews_.end()) {
      const std::uint32_t from = pbest->first;
      StagedCommand entry = std::move(pbest->second);
      previews_.erase(pbest);
      for (auto old = previews_.begin(); old != previews_.end();) {
        old = (old->second.type_id == expected_type_id && old->second.seq < entry.seq)
                  ? previews_.erase(old)
                  : std::next(old);
      }
      ++staged_count_;
      ++stage_consumed_;
      ++stage_cross_thread_;
      last_staged_thread_ = from;
      last_staged_fingerprint_ = entry.fingerprint;
      last_taken_thread_ = thread_id;
      last_taken_from_thread_ = from;
      last_taken_fingerprint_ = entry.fingerprint;
      return std::move(entry.payload);
    }
  }
  ++stage_misses_;
  last_miss_thread_ = thread_id;
  return std::nullopt;
}

void LuaBridge::clear_stage(std::uint32_t thread_id) {
  const std::lock_guard lock(mutex_);
  staged_.erase(thread_id);
  previews_.erase(thread_id);
}

core::Result<std::uint64_t> LuaBridge::enqueue_replay(mf3::sync::ReplayJob job) {
  const auto header = core::parse_api_cmd_header(job.cmd_data);
  if (!header) {
    return core::fail(header.error());
  }
  const std::lock_guard lock(mutex_);
  if (pending_.size() >= cfg_.max_replay_queue) {
    return core::fail(core::Errc::TooLarge);
  }
  const bool gui_only = (header->type_id == mf3::core::kWorldBuildProposalCmdTypeId);
  const std::uint64_t id = next_job_id_++;
  job.job_id = id;
  job.cmd_type_id = header->type_id;
  pending_.push_back(PendingJob{
      .job = std::move(job),
      .allow_gui_anytime = gui_only,
      .gui_only = gui_only,
  });
  ++enqueued_;
  world_book_.note_activity(now_ms());
  return id;
}

bool LuaBridge::enqueue_sim_control(mf3::core::Tick tick, bool paused, std::uint8_t speed) {
  const std::lock_guard lock(mutex_);
  if (pending_.size() >= cfg_.max_replay_queue) {
    return false;
  }
  const std::int64_t speedup = paused ? 0 : static_cast<std::int64_t>(speed);
  mf3::sync::ReplayJob job;
  job.job_id = next_job_id_++;
  job.tick = tick;
  job.client_id = 0;
  job.client_seq = 0;
  job.acting_company_id = 0;
  job.cmd_type_id = core::kGameSetSpeedCmdTypeId;
  job.cmd_data = core::encode_game_set_speed_cmd(speedup);
  pending_.push_back(PendingJob{.job = std::move(job), .allow_gui_anytime = true});
  ++enqueued_;
  world_book_.note_activity(now_ms());
  return true;
}

std::optional<mf3::sync::ReplayJob> LuaBridge::poll_replay(std::string_view role) {
  const bool gui_role = (role == "gui");
  if (!gui_role && role != "sim") {
    return std::nullopt;
  }
  const std::uint64_t now = now_ms();
  const std::lock_guard lock(mutex_);
  static_cast<void>(reap_timed_out_locked(now));
  if (pending_.empty() || in_flight_.size() >= cfg_.max_in_flight) {
    return std::nullopt;
  }
  std::optional<mf3::sync::ReplayJob> picked;
  if (gui_role && !paused_.load(std::memory_order_acquire)) {
    for (auto it = pending_.begin(); it != pending_.end(); ++it) {
      if (it->allow_gui_anytime) {
        picked = std::move(it->job);
        pending_.erase(it);
        break;
      }
    }
    if (!picked) {
      return std::nullopt;
    }
  } else if (const mf3::sync::TickStepper* stepper = tick_stepper_.load(std::memory_order_acquire);
             !gui_role &&
             (pending_.front().gui_only ||
              (stepper != nullptr && !stepper->sim_replay_allowed(pending_.front().job.tick)))) {
    // Route WorldBuildProposal exclusively through GUI guiUpdate (Main Thread), keeping
    // later sim commands queued until it executes so entity/tick ordering holds.
    // D-161: with a tick stepper, the script update that polls may also belong to an earlier
    // tick than the job's; the job waits for the update of its own tick.
    return std::nullopt;
  } else {
    picked = std::move(pending_.front().job);
    pending_.pop_front();
  }
  in_flight_.emplace(picked->job_id,
                     InFlightEntry{.job = *picked, .dispatched_at_ms = now, .via_add = gui_role});
  ++dispatched_;
  return picked;
}

bool LuaBridge::replays_settled(mf3::core::Tick tick) const {
  const bool paused = paused_.load(std::memory_order_acquire);
  const std::lock_guard lock(mutex_);
  for (const auto& [id, entry] : in_flight_) {
    if (entry.via_add && entry.job.tick <= tick) return false;
  }
  for (const PendingJob& pending : pending_) {
    if (pending.job.tick > tick) continue;
    if (paused || pending.gui_only || pending.allow_gui_anytime) return false;
  }
  return true;
}

AckStatus LuaBridge::ack_replay_status(std::uint64_t job_id, bool ok, std::string detail) {
  const std::lock_guard lock(mutex_);
  const auto it = in_flight_.find(job_id);
  if (it == in_flight_.end()) {
    const auto timed = timed_out_ids_.find(job_id);
    if (timed != timed_out_ids_.end()) {
      timed_out_ids_.erase(timed);
      ++late_acks_;
      return AckStatus::TimedOut;
    }
    return AckStatus::NotFound;
  }
  const mf3::sync::ReplayJob job = std::move(it->second.job);
  in_flight_.erase(it);
  world_book_.note_activity(now_ms());
  if (ok) {
    ++replayed_ok_;
  } else {
    ++replayed_fail_;
  }
  if (outcomes_.size() < cfg_.max_outcomes) {
    outcomes_.push_back(mf3::sync::ReplayOutcome{
        .job_id = job.job_id,
        .tick = job.tick,
        .client_id = job.client_id,
        .client_seq = job.client_seq,
        .cmd_type_id = job.cmd_type_id,
        .ok = ok,
        .detail = std::move(detail),
    });
  }
  return AckStatus::Ok;
}

bool LuaBridge::ack_replay(std::uint64_t job_id, bool ok, std::string detail) {
  return ack_replay_status(job_id, ok, std::move(detail)) == AckStatus::Ok;
}

std::size_t LuaBridge::reap_timed_out_in_flight() {
  const std::uint64_t now = now_ms();
  const std::lock_guard lock(mutex_);
  return reap_timed_out_locked(now);
}

std::vector<mf3::sync::ReplayOutcome> LuaBridge::take_outcomes() {
  const std::lock_guard lock(mutex_);
  return std::exchange(outcomes_, {});
}

void LuaBridge::clear_pending() {
  const std::lock_guard lock(mutex_);
  staged_.clear();
  pending_.clear();
  in_flight_.clear();
  timed_out_order_.clear();
  timed_out_ids_.clear();
  world_book_.reset();
}

bool LuaBridge::begin_replay_scope_current_thread() noexcept {
  try {
    if (t_replay_scopes.size() >= kMaxReplayScopeDepth) {
      return false;
    }
    t_replay_scopes.push_back(std::make_unique<mf3::sync::ReplayScope>());
    return true;
  } catch (...) {  // NOLINT: never throw across IPC
    return false;
  }
}

bool LuaBridge::end_replay_scope_current_thread() noexcept {
  if (t_replay_scopes.empty()) {
    return false;
  }
  t_replay_scopes.pop_back();
  return true;
}

std::size_t LuaBridge::reset_replay_scope_current_thread() noexcept {
  const std::size_t cleared = t_replay_scopes.size();
  t_replay_scopes.clear();
  return cleared;
}

std::size_t LuaBridge::replay_scope_depth_current_thread() noexcept {
  return t_replay_scopes.size();
}

std::string LuaBridge::handle_ipc(std::string_view body, std::uint32_t thread_id) {
  // cmd.ping:<codec_ver>:<schema_fp>
  if (body.starts_with("cmd.ping:")) {
    const std::string_view rest = body.substr(9U);
    const std::size_t sep = rest.find(':');
    if (sep == std::string_view::npos) {
      return "ERR:bad_ping";
    }
    const auto ver = parse_uint<std::uint32_t>(rest.substr(0, sep));
    const std::string_view fp = rest.substr(sep + 1U);
    if (!ver || *ver != core::kApiCmdCodecVersion) {
      return "ERR:codec_version";
    }
    if (!is_valid_fingerprint(fp)) {
      return "ERR:bad_fingerprint";
    }
    const std::lock_guard lock(mutex_);
    if (!schema_fp_.empty() && schema_fp_ != fp) {
      return "ERR:schema_mismatch";
    }
    if (schema_fp_.empty()) {
      schema_fp_ = std::string(fp);
    }
    ++pings_;
    return std::string("OK:bridge_v1:") + (paused_.load(std::memory_order_acquire) ? "1" : "0");
  }

  // cmd.stage:<type_id>:<hex_payload>
  if (body.starts_with("cmd.stage:")) {
    const std::string_view rest = body.substr(10U);
    const std::size_t sep = rest.find(':');
    if (sep == std::string_view::npos) {
      return "ERR:bad_stage";
    }
    const auto type_id = parse_uint<std::uint16_t>(rest.substr(0, sep));
    if (!type_id || *type_id > core::kMaxApiCmdTypeId) {
      return "ERR:bad_type";
    }
    auto bytes = core::hex_decode(rest.substr(sep + 1U), core::kMaxCmdData);
    if (!bytes) {
      return "ERR:hex:" + std::string(core::to_string(bytes.error()));
    }
    const auto res = stage_cmd(thread_id, *type_id, std::move(*bytes));
    if (!res) {
      return "ERR:stage:" + std::string(core::to_string(res.error()));
    }
    return "OK";
  }

  // cmd.stage_preview:<type_id>:<hex_payload>
  if (body.starts_with("cmd.stage_preview:")) {
    const std::string_view rest = body.substr(18U);
    const std::size_t sep = rest.find(':');
    if (sep == std::string_view::npos) {
      return "ERR:bad_stage";
    }
    const auto type_id = parse_uint<std::uint16_t>(rest.substr(0, sep));
    if (!type_id || *type_id > core::kMaxApiCmdTypeId) {
      return "ERR:bad_type";
    }
    auto bytes = core::hex_decode(rest.substr(sep + 1U), core::kMaxCmdData);
    if (!bytes) {
      return "ERR:hex:" + std::string(core::to_string(bytes.error()));
    }
    const auto res = stage_preview(thread_id, *type_id, std::move(*bytes));
    if (!res) {
      return "ERR:stage:" + std::string(core::to_string(res.error()));
    }
    return "OK";
  }

  // cmd.clear
  if (body == "cmd.clear") {
    clear_stage(thread_id);
    return "OK";
  }

  // cmd.poll:<sim|gui>
  if (body.starts_with("cmd.poll:")) {
    const std::string_view role = body.substr(9U);
    if (role != "sim" && role != "gui") {
      return "ERR:bad_role";
    }
    if (role == "gui") {
      gui_heartbeats_.fetch_add(1, std::memory_order_relaxed);
    }
    const auto job = poll_replay(role);
    if (!job) {
      return "NONE";
    }
    return "JOB:" + std::to_string(job->job_id) + ":" + std::to_string(job->tick) + ":" +
           std::to_string(job->client_id) + ":" + std::to_string(job->client_seq) + ":" +
           std::to_string(job->acting_company_id) + ":" + std::to_string(job->cmd_type_id) + ":" +
           core::hex_encode(job->cmd_data);
  }

  // cmd.world_exit
  if (body == "cmd.world_exit") {
    world_exit_requested_.store(true, std::memory_order_release);
    return "OK";
  }

  // cmd.ack:<job_id>:ok | cmd.ack:<job_id>:err[:<detail>]
  if (body.starts_with("cmd.ack:")) {
    const std::string_view rest = body.substr(8U);
    const std::size_t sep1 = rest.find(':');
    if (sep1 == std::string_view::npos) {
      return "ERR:bad_ack";
    }
    const auto job_id = parse_uint<std::uint64_t>(rest.substr(0, sep1));
    if (!job_id) {
      return "ERR:bad_job_id";
    }
    const std::string_view status_part = rest.substr(sep1 + 1U);
    if (status_part == "ok") {
      return ack_reply_for(ack_replay_status(*job_id, true));
    }
    if (status_part == "err") {
      return ack_reply_for(ack_replay_status(*job_id, false));
    }
    if (status_part.starts_with("err:")) {
      return ack_reply_for(ack_replay_status(*job_id, false, std::string(status_part.substr(4U))));
    }
    return "ERR:bad_ack_status";
  }

  // cmd.replay_scope:begin | cmd.replay_scope:end | cmd.replay_scope:reset
  if (body == "cmd.replay_scope:begin") {
    return begin_replay_scope_current_thread() ? "OK" : "ERR:depth";
  }
  if (body == "cmd.replay_scope:end") {
    return end_replay_scope_current_thread() ? "OK" : "ERR:unbalanced";
  }
  if (body == "cmd.replay_scope:reset") {
    return "OK:" + std::to_string(reset_replay_scope_current_thread());
  }

  // cmd.refuse -> OK:<0|1>:<inactive|intercept|resync>
  if (body == "cmd.refuse") {
    const SessionGate gate = session_gate();
    const char* name = gate == SessionGate::Intercept ? "intercept"
                       : gate == SessionGate::Resync  ? "resync"
                                                      : "inactive";
    return std::string("OK:") + (cfg_.build_preview_refuse ? "1" : "0") + ":" + name;
  }

  // cmd.build_wire -> OK:<0|1> (config `build_wire`, tree mode of type 52, D-113)
  if (body == "cmd.build_wire") {
    return cfg_.build_wire ? "OK:1" : "OK:0";
  }

  // cmd.build_costs -> OK:<0|1> (config `build_costs`, booking of the build cost difference, D-123)
  if (body == "cmd.build_costs") {
    return cfg_.build_costs ? "OK:1" : "OK:0";
  }

  // cmd.build_native_forms -> OK:<0|1> (config `build_native_forms`, exact removal forms, D-166)
  if (body == "cmd.build_native_forms") {
    return cfg_.build_native_forms ? "OK:1" : "OK:0";
  }

  // Test automation mailbox (D-122, config `auto_jobs`), between the `--script` state (driver) and
  // the GUI state (build agent). cmd.auto_enabled -> OK:<0|1>; cmd.auto_put_job:<text> and
  // cmd.auto_put_res:<text> -> OK | ERR:off_or_full; cmd.auto_take_job and cmd.auto_take_res ->
  // EMPTY | JOB:<text> | RES:<text>.
  if (body == "cmd.auto_enabled") {
    return auto_mailbox_.enabled() ? "OK:1" : "OK:0";
  }
  if (body.starts_with("cmd.auto_put_job:")) {
    return auto_mailbox_.put_job(body.substr(17U)) ? "OK" : "ERR:off_or_full";
  }
  if (body.starts_with("cmd.auto_put_res:")) {
    return auto_mailbox_.put_result(body.substr(17U)) ? "OK" : "ERR:off_or_full";
  }
  if (body == "cmd.auto_take_job") {
    const auto job = auto_mailbox_.take_job();
    return job ? "JOB:" + *job : std::string("EMPTY");
  }
  if (body == "cmd.auto_take_res") {
    const auto res = auto_mailbox_.take_result();
    return res ? "RES:" + *res : std::string("EMPTY");
  }
  // cmd.auto_set:<slot>:<text> -> OK | ERR:off_or_full (an empty text clears the slot);
  // cmd.auto_get:<slot> -> EMPTY | STATE:<text>. The slots survive a reload of the GUI Lua state
  // (D-133).
  if (body.starts_with("cmd.auto_set:")) {
    const std::string_view rest = body.substr(13U);
    const auto colon = rest.find(':');
    if (colon == std::string_view::npos) return "ERR:bad_args";
    return auto_mailbox_.set_state(rest.substr(0U, colon), rest.substr(colon + 1U))
               ? "OK"
               : "ERR:off_or_full";
  }
  if (body.starts_with("cmd.auto_get:")) {
    const auto text = auto_mailbox_.get_state(body.substr(13U));
    return text ? "STATE:" + *text : std::string("EMPTY");
  }

  // cmd.state_want -> OFF | NONE | WANT:<epoch>
  if (body == "cmd.state_want") {
    if (!cfg_.world_sums) {
      return "OFF";
    }
    const auto epoch = world_book_.want();
    return epoch ? "WANT:" + std::to_string(*epoch) : std::string("NONE");
  }

  // cmd.state_report:<epoch>:<money>:<edges>:<nodes>:<accounts>:<edge_count>:<node_count>
  // (the three digests are 16 lowercase hex digits, 0 = lane could not be read)
  if (body.starts_with("cmd.state_report:")) {
    if (!cfg_.world_sums) {
      return "OFF";
    }
    const auto report = parse_world_report(body.substr(17U));
    if (!report) {
      return "ERR:bad_report";
    }
    return world_book_.accept(*report) ? std::string("OK") : std::string("ERR:stale");
  }

  // cmd.status
  if (body == "cmd.status") {
    static_cast<void>(reap_timed_out_in_flight());
    const auto st = stats();
    return "OK:pending=" + std::to_string(st.pending) +
           ":inflight=" + std::to_string(st.in_flight) + ":ok=" + std::to_string(st.replayed_ok) +
           ":fail=" + std::to_string(st.replayed_fail) +
           ":timeout=" + std::to_string(st.replayed_timeout) +
           ":late_ack=" + std::to_string(st.late_acks) + ":staged=" + std::to_string(st.staged) +
           ":paused=" + (paused_.load(std::memory_order_acquire) ? "1" : "0");
  }

  return "ERR:unknown_cmd";
}

LuaBridgeStats LuaBridge::stats() const {
  const std::lock_guard lock(mutex_);
  return LuaBridgeStats{
      .staged = staged_count_,
      .stage_previews = preview_count_,
      .stage_consumed = stage_consumed_,
      .stage_mismatches = stage_mismatches_,
      .stage_cross_thread = stage_cross_thread_,
      .stage_misses = stage_misses_,
      .stage_expired = stage_expired_,
      .last_staged_thread = last_staged_thread_,
      .last_staged_fingerprint = last_staged_fingerprint_,
      .last_taken_thread = last_taken_thread_,
      .last_taken_from_thread = last_taken_from_thread_,
      .last_taken_fingerprint = last_taken_fingerprint_,
      .last_miss_thread = last_miss_thread_,
      .enqueued = enqueued_,
      .dispatched = dispatched_,
      .replayed_ok = replayed_ok_,
      .replayed_fail = replayed_fail_,
      .replayed_timeout = replayed_timeout_,
      .late_acks = late_acks_,
      .pings = pings_,
      .pending = pending_.size(),
      .in_flight = in_flight_.size(),
  };
}

std::string LuaBridge::schema_fingerprint() const {
  const std::lock_guard lock(mutex_);
  return schema_fp_;
}

}  // namespace mf3::bridge
