#include "mf3/bridge/menu_mod_sync.hpp"

#include <algorithm>
#include <array>
#include <set>

namespace mf3::bridge {

namespace {

using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;
using mf3::core::ModKind;
using mf3::core::PackageLookup;
using mf3::core::SyncError;

constexpr std::string_view kHexDigits = "0123456789abcdef";

std::optional<ModKind> kind_from_menu(std::string_view kind) {
  if (kind == "mp_self") {
    return ModKind::MpSelf;
  }
  if (kind == "builtin") {
    return ModKind::BuiltIn;
  }
  if (kind == "modhub") {
    return ModKind::ModHub;
  }
  if (kind == "local") {
    return ModKind::Local;
  }
  return std::nullopt;
}

std::string_view kind_to_menu(ModKind kind) noexcept {
  switch (kind) {
    case ModKind::MpSelf:
      return "mp_self";
    case ModKind::BuiltIn:
      return "builtin";
    case ModKind::ModHub:
      return "modhub";
    case ModKind::Local:
    case ModKind::Dlc:
      return "local";
  }
  return "local";
}

std::string_view source_of(ModKind kind) noexcept {
  switch (kind) {
    case ModKind::MpSelf:
      return "UserMods";
    case ModKind::BuiltIn:
      return "BuiltInMods";
    case ModKind::ModHub:
      return "mod.io";
    case ModKind::Local:
      return "UserMods";
    case ModKind::Dlc:
      return "DLC";
  }
  return "";
}

std::optional<SyncError> error_from_name(std::string_view name) {
  for (auto c = static_cast<std::uint8_t>(SyncError::ProtocolMismatch);
       c <= static_cast<std::uint8_t>(SyncError::RestartRequired); ++c) {
    if (mf3::core::to_string(static_cast<SyncError>(c)) == name) {
      return static_cast<SyncError>(c);
    }
  }
  return std::nullopt;
}

}  // namespace

std::string to_hex(const Hash256& hash) {
  std::string out;
  out.reserve(hash.size() * 2);
  for (const std::uint8_t b : hash) {
    out.push_back(kHexDigits[b >> 4U]);
    out.push_back(kHexDigits[b & 0x0FU]);
  }
  return out;
}

std::optional<Hash256> from_hex(std::string_view text) {
  if (text.size() != 64) {
    return std::nullopt;
  }
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    return -1;
  };
  Hash256 out{};
  for (std::size_t i = 0; i < out.size(); ++i) {
    const int hi = nibble(text[2 * i]);
    const int lo = nibble(text[2 * i + 1]);
    if (hi < 0 || lo < 0) {
      return std::nullopt;
    }
    out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  return out;
}

LobbyHashesReply handle_lobby_hashes(const mf3::core::ISha256& sha,
                                     const HashingPackageIndex& index,
                                     const LobbyHashesRequest& request) {
  LobbyHashesReply reply;
  std::set<std::string> done;
  for (const std::string& id : request.mods) {
    if (!done.insert(id).second) {
      continue;
    }
    const AnyLookup found = index.lookup_any(id);
    switch (found.info.status) {
      case PackageLookup::Ready:
        reply.hashes.emplace_back(id, to_hex(found.info.summary.content_hash));
        break;
      case PackageLookup::Pending:
        reply.pending = true;
        break;
      case PackageLookup::Missing:
        reply.unavailable.push_back(id);
        break;
    }
  }

  if (!request.mp_mods.empty()) {
    std::vector<mf3::core::SyncMod> mods;
    bool complete = true;
    std::set<std::string> seen;
    for (const std::string& id : request.mp_mods) {
      if (!seen.insert(id).second) {
        continue;
      }
      const mf3::core::PackageInfo info = index.lookup(id, ModKind::MpSelf);
      if (info.status == PackageLookup::Pending) {
        reply.pending = true;
        complete = false;
      } else if (info.status == PackageLookup::Missing) {
        if (done.insert(id).second) {
          reply.unavailable.push_back(id);
        }
        complete = false;
      } else {
        mf3::core::SyncMod mod;
        mod.id = id;
        mod.kind = ModKind::MpSelf;
        mod.revision = info.summary.revision;
        mod.content_hash = info.summary.content_hash;
        mods.push_back(std::move(mod));
      }
    }
    if (complete) {
      reply.mp_self = to_hex(mf3::core::mp_self_digest(sha, mods));
    }
  }
  return reply;
}

mf3::core::Result<mf3::core::HostManifestRequest> to_host_request(const MenuManifest& menu) {
  mf3::core::HostManifestRequest out;
  out.mp_version = menu.mp_version;
  for (const MenuMod& m : menu.mods) {
    if (m.mod_id.empty()) {
      return fail(Errc::BadValue);
    }
    const auto kind = kind_from_menu(m.kind);
    if (!kind) {
      return fail(Errc::BadValue);  // includes "dlc": DLCs travel in `dlcs`
    }
    mf3::core::HostMod host;
    host.id = m.mod_id;
    host.kind = *kind;
    host.modhub_mod_id = m.modhub_mod_id;
    out.mods.push_back(std::move(host));
  }
  for (const std::string& dlc : menu.dlcs) {
    if (dlc.empty()) {
      return fail(Errc::BadValue);
    }
    out.dlcs.push_back(dlc);
  }
  for (const auto& [mod_id, values] : menu.mod_params) {
    mf3::core::SyncModParams params;
    params.mod_id = mod_id;
    params.values = values;
    std::ranges::sort(params.values,
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    if (std::ranges::adjacent_find(params.values, [](const auto& a, const auto& b) {
          return a.first == b.first;
        }) != params.values.end()) {
      return fail(Errc::BadValue);
    }
    out.mod_params.push_back(std::move(params));
  }
  return out;
}

MenuManifest to_menu_manifest(const mf3::core::ModSyncManifest& manifest, std::uint32_t rev) {
  MenuManifest out;
  out.rev = rev;
  out.mp_version = manifest.mp_version;
  out.mp_content_hash = to_hex(manifest.mp_digest);
  std::uint32_t order = 0;
  for (const mf3::core::SyncMod& m : manifest.mods) {
    MenuMod mod;
    mod.mod_id = m.id;
    mod.kind = std::string(kind_to_menu(m.kind));
    mod.source = std::string(source_of(m.kind));
    mod.modhub_mod_id = m.modhub_mod_id == 0 ? std::string() : std::to_string(m.modhub_mod_id);
    mod.order = ++order;
    mod.revision = m.revision;
    mod.size = m.total_size;
    mod.file_count = m.file_count;
    if (m.kind != ModKind::Local) {
      mod.content_hash = to_hex(m.content_hash);
    }
    out.mods.push_back(std::move(mod));
  }
  for (const mf3::core::SyncDlc& d : manifest.dlcs) {
    out.dlcs.push_back(d.id);
  }
  for (const mf3::core::SyncModParams& p : manifest.mod_params) {
    out.mod_params.emplace_back(p.mod_id, p.values);
  }
  return out;
}

mf3::core::Result<MenuStatusResult> to_sync_status(const MenuModStatus& menu) {
  using mf3::core::SyncState;
  static constexpr std::array<std::pair<std::string_view, SyncState>, 5> kStates{{
      {"CHECKING", SyncState::Checking},
      {"DOWNLOADING", SyncState::Downloading},
      {"VERIFYING", SyncState::Verifying},
      {"READY", SyncState::Ready},
      {"FAILED", SyncState::Failed},
  }};
  const auto it =
      std::ranges::find_if(kStates, [&](const auto& s) { return s.first == menu.state; });
  if (it == kStates.end()) {
    return fail(Errc::BadValue);
  }
  MenuStatusResult out;
  out.status.state = it->second;
  out.status.completed = menu.completed;
  out.status.total = menu.total;
  out.status.active_mod = menu.active;
  for (const std::string& name : menu.errors) {
    if (const auto code = error_from_name(name)) {
      out.status.issues.push_back(mf3::core::SyncIssue{*code, "", 0});
    } else {
      out.unmapped.push_back(name);
    }
  }
  return out;
}

}  // namespace mf3::bridge
