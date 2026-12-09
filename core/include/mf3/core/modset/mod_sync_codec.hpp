#pragma once

// Byte format of the two mod-sync messages (docs/MOD_SYNC.md §5): the payloads of MOD_MANIFEST
// (host to join) and MOD_SYNC_STATUS (join to host). Little-endian, fixed-width, no floats, like
// the rest of the protocol (docs/PROTOCOL.md §1). Framing, message type numbers and the lobby state
// are net/ work and are specified in docs/testing/prompts/mod_sync_net.md; this file only turns the
// structs of mod_sync.hpp into bytes and back. Every count is checked against the remaining bytes
// before anything is allocated.

#include <cstddef>
#include <span>

#include "mf3/core/modset/mod_sync.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

// Limits of the manifest payload. A save with 70 mods needs about 15 KB; the cap leaves room for
// long modParams lists. It is larger than the 4 KiB pre-handshake frame limit on purpose: the
// manifest travels after HELLO_ACCEPT (mod_sync.md §8).
constexpr std::size_t kMaxManifestBytes = 1U << 20;
constexpr std::size_t kMaxManifestMods = 4096;
constexpr std::size_t kMaxManifestDlcs = 64;
constexpr std::size_t kMaxManifestParamMods = 4097;  // every mod plus the base game key ""
constexpr std::size_t kMaxManifestParamKeys = 1024;
constexpr std::size_t kMaxStatusIssues = 256;

// Layout of the manifest:
//   u32 protocol_version, u32 capabilities, string mp_version, hash mp_digest,
//   u32 dlc_count   { string id, u32 revision }                          strictly ascending by id
//   u32 mod_count   { string id, u8 kind, u64 modhub_mod_id, u32 revision, u64 total_size,
//                     u32 file_count, hash content_hash }                load order
//   u32 param_mods  { string mod_id, u32 key_count { string key, i64 value } }   strictly ascending
// `string` is u16 length + UTF-8. encode_manifest sorts nothing: it fails with BadValue when the
// manifest is not in canonical form (call canonicalize first), so equal manifests give equal bytes.
// decode_manifest applies the same validation (validate_manifest) and rejects trailing bytes.
[[nodiscard]] Result<Bytes> encode_manifest(const ModSyncManifest& manifest);
[[nodiscard]] Result<ModSyncManifest> decode_manifest(std::span<const std::uint8_t> bytes);

// Layout of the status:
//   u8 state, u32 completed, u32 total, string active_mod,
//   u32 issue_count { u8 code, string mod_id, u32 count }
[[nodiscard]] Result<Bytes> encode_status(const ModSyncStatus& status);
[[nodiscard]] Result<ModSyncStatus> decode_status(std::span<const std::uint8_t> bytes);

}  // namespace mf3::core
