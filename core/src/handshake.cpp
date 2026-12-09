#include "mf3/core/net/handshake.hpp"

#include <algorithm>

#include "mf3/core/modset/mod_sync.hpp"

namespace mf3::core {
namespace {

bool valid_player_name(std::string_view name) {
  if (name.empty() || name.size() > kMaxPlayerName) {
    return false;
  }
  return std::ranges::none_of(name, [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return u < 0x20U || u == 0x7FU;
  });
}

}  // namespace

FirstFrameAction classify_first_frame(const FrameHeader& h) noexcept {
  if (h.msg_type != MsgType::HelloReq) {
    return FirstFrameAction::Close;
  }
  return h.proto_ver == kProtoVersion ? FirstFrameAction::Proceed
                                      : FirstFrameAction::RejectProtoMismatch;
}

std::optional<RejectReason> check_hello(const HelloReq& req, const HostHandshakeConfig& cfg,
                                        std::uint32_t connected_clients) {
  if (cfg.fail_closed) {
    return RejectReason::FailClosed;
  }
  if (!valid_player_name(req.player_name)) {
    return RejectReason::BadHandshake;
  }
  if (cfg.session_in_progress) {
    return RejectReason::SessionInProgress;
  }
  // Cap effective max_clients so HELLO_ACCEPT always fits in pre-handshake 4 KiB.
  const std::uint32_t effective_max_clients =
      std::min<std::uint32_t>(cfg.max_clients, static_cast<std::uint32_t>(kMaxPeersInHello));
  if (connected_clients >= effective_max_clients) {
    return RejectReason::ServerFull;
  }
  if (req.game_build != cfg.game_build) {
    return RejectReason::BuildMismatch;
  }
  if (req.hook_set_sha256 != cfg.hook_set_sha256) {
    return RejectReason::HookHashMismatch;
  }
  if ((req.client_caps & kCapModhubSync) != 0) {
    if (!cfg.lobby_available) {
      return RejectReason::FailClosed;
    }
    return cfg.lobby_closed ? std::optional<RejectReason>{RejectReason::SessionInProgress}
                            : std::nullopt;
  }
  if (req.mod_set_sha256 != cfg.mod_set_sha256) {
    return RejectReason::ModMismatch;
  }
  if (req.save_sha256 != cfg.save_sha256) {
    return RejectReason::SaveMismatch;
  }
  return std::nullopt;
}

RejectReason effective_reject_reason(const FrameHeader& h, const HelloReject& reject) noexcept {
  return h.proto_ver != kProtoVersion ? RejectReason::ProtoMismatch : reject.reason;
}

Result<Bytes> canonical_hook_set(std::uint32_t game_build, std::uint32_t mf3_version,
                                 std::span<const std::string> hook_ids) {
  std::vector<std::string> ids(hook_ids.begin(), hook_ids.end());
  std::ranges::sort(ids);
  if (std::ranges::adjacent_find(ids) != ids.end()) {
    return fail(Errc::BadValue);
  }
  Bytes out;
  ByteWriter w(out);
  w.u32(game_build);
  w.u32(mf3_version);
  w.u32(static_cast<std::uint32_t>(ids.size()));
  for (const std::string& id : ids) {
    w.string(id);
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<Bytes> canonical_mod_set(std::span<const ModFileEntry> files) {
  std::vector<const ModFileEntry*> sorted;
  sorted.reserve(files.size());
  for (const ModFileEntry& f : files) {
    sorted.push_back(&f);
  }
  std::ranges::sort(sorted,
                    [](const ModFileEntry* a, const ModFileEntry* b) { return a->path < b->path; });
  const auto same_path = [](const ModFileEntry* a, const ModFileEntry* b) {
    return a->path == b->path;
  };
  if (std::ranges::adjacent_find(sorted, same_path) != sorted.end()) {
    return fail(Errc::BadValue);
  }
  Bytes out;
  ByteWriter w(out);
  w.u32(static_cast<std::uint32_t>(sorted.size()));
  for (const ModFileEntry* f : sorted) {
    w.string(f->path);
    w.u64(f->size);
    w.hash(f->content_sha256);
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<Hash256> hook_set_hash(const ISha256& sha, std::uint32_t game_build,
                              std::uint32_t mf3_version, std::span<const std::string> hook_ids) {
  auto bytes = canonical_hook_set(game_build, mf3_version, hook_ids);
  if (!bytes) {
    return fail(bytes.error());
  }
  return sha.compute(*bytes);
}

Result<Hash256> mod_set_hash(const ISha256& sha, std::span<const ModFileEntry> files) {
  auto bytes = canonical_mod_set(files);
  if (!bytes) {
    return fail(bytes.error());
  }
  return sha.compute(*bytes);
}

}  // namespace mf3::core
