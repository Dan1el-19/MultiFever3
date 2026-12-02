#pragma once

// SHA-256 through BCrypt (Windows only): the production ISha256, and a streaming file
// hasher for mod packages (a file is hashed in chunks, never held in memory whole).
// Not part of the portable library: needs bcrypt.lib (target mf3::bcrypt).

#include <cstdint>
#include <filesystem>

#include "mf3/bridge/mod_collect.hpp"
#include "mf3/core/hash.hpp"
#include "mf3/core/types.hpp"

namespace mf3::bridge {

class BcryptSha256 final : public mf3::core::ISha256, public IFileHasher {
 public:
  // Chunk of the streaming file hash.
  static constexpr std::size_t kChunkBytes = 1U << 20;

  BcryptSha256() noexcept;
  ~BcryptSha256() override;

  // False when BCrypt did not provide SHA-256 (not expected on any supported Windows).
  // Then compute() returns an all-zero digest, so callers MUST check this first and
  // stay fail-closed; hash_file() returns NotFound.
  [[nodiscard]] bool available() const noexcept { return alg_ != nullptr; }

  [[nodiscard]] mf3::core::Hash256 compute(std::span<const std::uint8_t> data) const override;

  // Streams the file in kChunkBytes pieces. NotFound when it cannot be read completely
  // (also when it changes size while being read) or BCrypt is unavailable.
  [[nodiscard]] mf3::core::Result<FileDigest> hash_file(
      const std::filesystem::path& file) const override;

 private:
  void* alg_ = nullptr;  // BCRYPT_ALG_HANDLE
  unsigned long object_size_ = 0;
};

}  // namespace mf3::bridge
