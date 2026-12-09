#pragma once

// Builds the ModSetManifest (core/modset, docs/MOD_SET.md) of this machine: finds the
// installed packages on disk, picks the active ones in the order of the list it is
// given, and hashes their files. Portable (std::filesystem), no game headers.
//
// NOT done here, and not established yet: where the ACTIVE list comes from at run time.
// The source of truth for a session is the list of the loaded save (GameModDesc +
// modParams); how to read it from the running game is open (docs/MOD_SET.md, section 4).
// This code takes that list as an input.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "mf3/core/hash.hpp"
#include "mf3/core/modset/mod_manifest.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

enum class PackageSource : std::uint8_t {
  BuiltIn,  // <game>/mods/release/<folder>
  User,     // <user>/mods/<folder>   (user = %APPDATA%\Transport Fever 3 for GOG/Epic)
  Dlc,      // <game>/dlcs/<folder>
  ModHub,   // <modhub_dir>/<mod.io id> (C:\Users\Public\mod.io\10640\mods on build 40444)
};

struct ModRoots {
  std::filesystem::path game_dir;
  std::filesystem::path user_dir;
};

// One installed package, as found on disk. `mod_id` is the "modId" of its mod.json, which
// is also the id the game uses (the folder name is not).
struct InstalledPackage {
  std::string mod_id;
  std::uint32_t revision = 0;
  bool auto_activate = false;
  PackageSource source = PackageSource::BuiltIn;
  std::filesystem::path dir;
};

struct Installed {
  std::vector<InstalledPackage> packages;  // sorted by dir
  std::vector<std::string> problems;       // e.g. "mods/x/mod.json: unreadable"
};

// Looks at <game>/mods/release/*, <user>/mods/*, <game>/dlcs/*. A missing root is not a
// problem. A folder without mod.json is skipped silently (e.g. the shared texture_cache);
// an unreadable or invalid mod.json is listed in `problems` and the folder is skipped.
[[nodiscard]] Installed discover_installed(const ModRoots& roots);

// The same plus the Mod Hub (mod.io) install directory, whose packages get PackageSource::ModHub
// (C:\Users\Public\mod.io\10640\mods on build 40444, [STAT] docs/research/mod_sync.md). The
// overload above leaves it out: handshake hashing (mod_set_sha256) keeps its three roots.
[[nodiscard]] Installed discover_installed(const ModRoots& roots,
                                           const std::filesystem::path& modhub_dir);

// An active mod as the loaded save lists it. `params` is the serialized parameters of the
// mod from the save (modParams), opaque to this code; empty means no parameters.
struct ActiveMod {
  std::string mod_id;
  mf3::core::Bytes params;
};

struct FileDigest {
  std::uint64_t size = 0;
  mf3::core::Hash256 sha256{};
};

// Port for hashing a file. Production: BcryptSha256 (bcrypt_sha256.hpp, Windows) streams the
// file in chunks. WholeFileHasher below (whole file in memory) is for tests and portable use.
class IFileHasher {
 public:
  IFileHasher() = default;
  IFileHasher(const IFileHasher&) = delete;
  IFileHasher& operator=(const IFileHasher&) = delete;
  IFileHasher(IFileHasher&&) = delete;
  IFileHasher& operator=(IFileHasher&&) = delete;
  virtual ~IFileHasher() = default;

  // NotFound when the file cannot be read, TooLarge when the implementation refuses its size.
  [[nodiscard]] virtual mf3::core::Result<FileDigest> hash_file(
      const std::filesystem::path& file) const = 0;
};

// Reads the whole file into memory and hashes it with an ISha256.
class WholeFileHasher final : public IFileHasher {
 public:
  static constexpr std::uint64_t kDefaultMaxBytes = 256ULL * 1024 * 1024;

  explicit WholeFileHasher(const mf3::core::ISha256& sha,
                           std::uint64_t max_bytes = kDefaultMaxBytes) noexcept
      : sha_(sha), max_bytes_(max_bytes) {}

  [[nodiscard]] mf3::core::Result<FileDigest> hash_file(
      const std::filesystem::path& file) const override;

 private:
  const mf3::core::ISha256& sha_;
  std::uint64_t max_bytes_;
};

// Files of a package that count: mod.json and everything under content/, except the
// generated caches. Anything else (_metadata, maps, tealdef, the root caches) does not.
[[nodiscard]] bool is_hashed_package_file(std::string_view relative_path) noexcept;

// Lists and hashes the files of one package directory.
[[nodiscard]] mf3::core::Result<std::vector<mf3::core::PackageFile>> hash_package_files(
    const std::filesystem::path& dir, const IFileHasher& hasher);

struct CollectReport {
  std::vector<std::string> problems;  // ids missing locally, duplicates, unreadable files
};

// Active mods, in the order of `active`, resolved against the installed packages. DLC are
// those installed packages with autoActivate (or listed in `active`); they go to
// manifest.dlcs and never to manifest.mods. Errors: NotFound (an active id is not
// installed, or a file cannot be read), Ambiguous (an id is installed twice), BadValue
// (duplicate id in `active`, invalid file name), TooLarge. `report` says which.
[[nodiscard]] mf3::core::Result<mf3::core::ModSetManifest> build_manifest(
    const Installed& installed, std::span<const ActiveMod> active, const IFileHasher& hasher,
    const mf3::core::ISha256& sha, CollectReport& report);

}  // namespace mf3::bridge
