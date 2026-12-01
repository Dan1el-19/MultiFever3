#pragma once

// The mod set digest v2 (mod_set_sha256 of the handshake): what the digest
// covers is described in docs/MOD_SET.md. This header is the pure part: it turns an
// already collected manifest into canonical bytes and a digest. Collecting the
// manifest (which mods are active, in which order, which files count) is the job of
// game_bridge/ and is NOT settled yet (docs/MOD_SET.md, "Not established").

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "mf3/core/hash.hpp"
#include "mf3/core/types.hpp"

namespace mf3::core {

// One file that belongs to a package. `path` is relative to the package root, UTF-8,
// '/' separators, no leading '/', no "." or ".." segment, no drive or colon.
struct PackageFile {
  std::string path;
  std::uint64_t size = 0;
  Hash256 content_sha256{};
};

// A mod or a DLC.
struct PackageEntry {
  std::string id;                  // modId; non-empty; compared bytewise
  std::uint32_t revision = 0;      // "revision" of mod.json [meaning in game: not established]
  Hash256 params_sha256{};         // digest of the parameters; all zero = no parameters
                                   // [format of the parameters: not established]
  std::vector<PackageFile> files;  // a set: any order, sorted by path in the digest
};

struct ModSetManifest {
  // Active mods in the strict load order of the game: the position is hashed.
  std::vector<PackageEntry> mods;
  // Active DLC: a set, sorted bytewise by id in the digest.
  std::vector<PackageEntry> dlcs;
};

constexpr std::uint32_t kModSetFormat = 2;

// Canonical bytes: "MF3MSET\0", u32 format, then the mods (u32 count, entries in the
// given order), then the DLC (u32 count, entries sorted by id). An entry is: string id,
// u32 revision, hash params, u32 file count, files sorted by path (string path, u64 size,
// hash). Errors: BadValue for an empty or duplicate id (within mods, within DLC), an
// empty, malformed or duplicate path; TooLarge when a string or count does not fit.
[[nodiscard]] Result<Bytes> canonical_mod_manifest(const ModSetManifest& manifest);

[[nodiscard]] Result<Hash256> mod_manifest_hash(const ISha256& sha, const ModSetManifest& manifest);

// True for a relative, normalized package path as described at PackageFile.
[[nodiscard]] bool is_valid_package_path(std::string_view path) noexcept;

}  // namespace mf3::core
