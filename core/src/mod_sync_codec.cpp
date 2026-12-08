#include "mf3/core/modset/mod_sync_codec.hpp"

#include <utility>

#include "mf3/core/net/byte_io.hpp"

namespace mf3::core {

namespace {

// Smallest encoded elements (an empty id is 2 bytes): used to bound a count by the bytes left.
constexpr std::size_t kMinDlcBytes = 2 + 4;
constexpr std::size_t kMinModBytes = 2 + 1 + 8 + 4 + 8 + 4 + 32;
constexpr std::size_t kMinParamModBytes = 2 + 4;
constexpr std::size_t kMinParamKeyBytes = 2 + 8;
constexpr std::size_t kMinIssueBytes = 1 + 2 + 4;
constexpr std::size_t kMaxString = 255;

bool valid_kind(std::uint8_t k) noexcept { return k <= static_cast<std::uint8_t>(ModKind::Local); }

bool valid_code(std::uint8_t c) noexcept {
  return c >= static_cast<std::uint8_t>(SyncError::ProtocolMismatch) &&
         c <= static_cast<std::uint8_t>(SyncError::RestartRequired);
}

}  // namespace

Result<Bytes> encode_manifest(const ModSyncManifest& m) {
  if (auto v = validate_manifest(m); !v) {
    return fail(v.error());
  }
  if (m.mods.size() > kMaxManifestMods || m.dlcs.size() > kMaxManifestDlcs ||
      m.mod_params.size() > kMaxManifestParamMods) {
    return fail(Errc::TooLarge);
  }
  Bytes out;
  ByteWriter w(out);
  w.u32(m.protocol_version);
  w.u32(m.capabilities);
  w.string(m.mp_version);
  w.hash(m.mp_digest);
  w.u32(static_cast<std::uint32_t>(m.dlcs.size()));
  for (const SyncDlc& d : m.dlcs) {
    w.string(d.id);
    w.u32(d.revision);
  }
  w.u32(static_cast<std::uint32_t>(m.mods.size()));
  for (const SyncMod& mod : m.mods) {
    w.string(mod.id);
    w.u8(static_cast<std::uint8_t>(mod.kind));
    w.u64(mod.modhub_mod_id);
    w.u32(mod.revision);
    w.u64(mod.total_size);
    w.u32(mod.file_count);
    w.hash(mod.content_hash);
  }
  w.u32(static_cast<std::uint32_t>(m.mod_params.size()));
  for (const SyncModParams& p : m.mod_params) {
    if (p.values.size() > kMaxManifestParamKeys) {
      return fail(Errc::TooLarge);
    }
    w.string(p.mod_id);
    w.u32(static_cast<std::uint32_t>(p.values.size()));
    for (const auto& kv : p.values) {
      w.string(kv.first);
      w.u64(static_cast<std::uint64_t>(kv.second));
    }
  }
  if (!w.ok() || out.size() > kMaxManifestBytes) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<ModSyncManifest> decode_manifest(std::span<const std::uint8_t> bytes) {
  if (bytes.size() > kMaxManifestBytes) {
    return fail(Errc::TooLarge);
  }
  ByteReader r(bytes);
  ModSyncManifest m;
  m.protocol_version = r.u32();
  m.capabilities = r.u32();
  m.mp_version = r.string(kMaxString);
  m.mp_digest = r.hash();

  const std::uint32_t dlcs = r.count(kMinDlcBytes, kMaxManifestDlcs);
  m.dlcs.reserve(dlcs);
  for (std::uint32_t i = 0; i < dlcs && r.ok(); ++i) {
    SyncDlc d;
    d.id = r.string(kMaxString);
    d.revision = r.u32();
    m.dlcs.push_back(std::move(d));
  }

  const std::uint32_t mods = r.count(kMinModBytes, kMaxManifestMods);
  m.mods.reserve(mods);
  for (std::uint32_t i = 0; i < mods && r.ok(); ++i) {
    SyncMod mod;
    mod.id = r.string(kMaxString);
    const std::uint8_t kind = r.u8();
    if (!valid_kind(kind)) {
      r.set_error(Errc::BadValue);
      break;
    }
    mod.kind = static_cast<ModKind>(kind);
    mod.modhub_mod_id = r.u64();
    mod.revision = r.u32();
    mod.total_size = r.u64();
    mod.file_count = r.u32();
    mod.content_hash = r.hash();
    m.mods.push_back(std::move(mod));
  }

  const std::uint32_t param_mods = r.count(kMinParamModBytes, kMaxManifestParamMods);
  m.mod_params.reserve(param_mods);
  for (std::uint32_t i = 0; i < param_mods && r.ok(); ++i) {
    SyncModParams p;
    p.mod_id = r.string(kMaxString);
    const std::uint32_t keys = r.count(kMinParamKeyBytes, kMaxManifestParamKeys);
    p.values.reserve(keys);
    for (std::uint32_t k = 0; k < keys && r.ok(); ++k) {
      std::string key = r.string(kMaxString);
      const auto value = static_cast<std::int64_t>(r.u64());
      p.values.emplace_back(std::move(key), value);
    }
    m.mod_params.push_back(std::move(p));
  }

  if (auto f = r.finish(); !f) {
    return fail(f.error());
  }
  if (auto v = validate_manifest(m); !v) {
    return fail(v.error());
  }
  return m;
}

Result<Bytes> encode_status(const ModSyncStatus& s) {
  if (s.issues.size() > kMaxStatusIssues || s.active_mod.size() > kMaxString ||
      static_cast<std::uint8_t>(s.state) > static_cast<std::uint8_t>(SyncState::Failed)) {
    return fail(Errc::TooLarge);
  }
  Bytes out;
  ByteWriter w(out);
  w.u8(static_cast<std::uint8_t>(s.state));
  w.u32(s.completed);
  w.u32(s.total);
  w.string(s.active_mod);
  w.u32(static_cast<std::uint32_t>(s.issues.size()));
  for (const SyncIssue& i : s.issues) {
    if (!valid_code(static_cast<std::uint8_t>(i.code)) || i.mod_id.size() > kMaxString) {
      return fail(Errc::BadValue);
    }
    w.u8(static_cast<std::uint8_t>(i.code));
    w.string(i.mod_id);
    w.u32(i.count);
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<ModSyncStatus> decode_status(std::span<const std::uint8_t> bytes) {
  ByteReader r(bytes);
  ModSyncStatus s;
  const std::uint8_t state = r.u8();
  if (state > static_cast<std::uint8_t>(SyncState::Failed)) {
    r.set_error(Errc::BadValue);
  }
  s.state = static_cast<SyncState>(state);
  s.completed = r.u32();
  s.total = r.u32();
  s.active_mod = r.string(kMaxString);
  const std::uint32_t n = r.count(kMinIssueBytes, kMaxStatusIssues);
  s.issues.reserve(n);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    SyncIssue issue;
    const std::uint8_t code = r.u8();
    if (!valid_code(code)) {
      r.set_error(Errc::BadValue);
      break;
    }
    issue.code = static_cast<SyncError>(code);
    issue.mod_id = r.string(kMaxString);
    issue.count = r.u32();
    s.issues.push_back(std::move(issue));
  }
  if (auto f = r.finish(); !f) {
    return fail(f.error());
  }
  return s;
}

}  // namespace mf3::core
