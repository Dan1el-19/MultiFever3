#include "mf3/bridge/bcrypt_sha256.hpp"

#include <windows.h>
// windows.h first: bcrypt.h needs its types.
#include <bcrypt.h>

#include <fstream>
#include <memory>
#include <vector>

namespace mf3::bridge {

namespace {

using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Hash256;

// One running hash. Destroyed on every path out of the function that owns it.
class HashStream {
 public:
  HashStream(void* alg, unsigned long object_size) : object_(object_size) {
    ok_ = BCRYPT_SUCCESS(BCryptCreateHash(static_cast<BCRYPT_ALG_HANDLE>(alg), &handle_,
                                          object_.data(), object_size, nullptr, 0, 0));
  }
  HashStream(const HashStream&) = delete;
  HashStream& operator=(const HashStream&) = delete;
  ~HashStream() {
    if (handle_ != nullptr) {
      BCryptDestroyHash(handle_);
    }
  }

  [[nodiscard]] bool ok() const noexcept { return ok_; }

  bool update(const std::uint8_t* data, std::size_t size) {
    // BCryptHashData takes a ULONG: feed it in pieces below 4 GiB.
    while (size > 0) {
      const ULONG n = size > 0x40000000U ? 0x40000000U : static_cast<ULONG>(size);
      if (!BCRYPT_SUCCESS(BCryptHashData(handle_, const_cast<PUCHAR>(data), n, 0))) {
        return false;
      }
      data += n;
      size -= n;
    }
    return true;
  }

  bool finish(Hash256& out) {
    return BCRYPT_SUCCESS(BCryptFinishHash(handle_, out.data(), static_cast<ULONG>(out.size()), 0));
  }

 private:
  std::vector<UCHAR> object_;
  BCRYPT_HASH_HANDLE handle_ = nullptr;
  bool ok_ = false;
};

// ISha256Stream over HashStream. A failure anywhere (no provider, create, update) is
// remembered and finalize() then returns an all-zero digest, like BcryptSha256::compute().
class BcryptStream final : public mf3::core::ISha256Stream {
 public:
  BcryptStream(void* alg, unsigned long object_size) {
    if (alg != nullptr) {
      hash_ = std::make_unique<HashStream>(alg, object_size);
      ok_ = hash_->ok();
    }
  }

  void update(std::span<const std::uint8_t> data) override {
    if (ok_ && !hash_->update(data.data(), data.size())) {
      ok_ = false;
    }
  }

  [[nodiscard]] Hash256 finalize() override {
    Hash256 out{};
    if (!ok_ || !hash_->finish(out)) {
      out.fill(0);
    }
    ok_ = false;  // a finished hash cannot be reused
    return out;
  }

 private:
  std::unique_ptr<HashStream> hash_;
  bool ok_ = false;
};

}  // namespace

BcryptSha256::BcryptSha256() noexcept {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
    return;
  }
  DWORD size = 0;
  DWORD written = 0;
  if (!BCRYPT_SUCCESS(BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size),
                                        sizeof(size), &written, 0))) {
    BCryptCloseAlgorithmProvider(alg, 0);
    return;
  }
  alg_ = alg;
  object_size_ = size;
}

BcryptSha256::~BcryptSha256() {
  if (alg_ != nullptr) {
    BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(alg_), 0);
  }
}

Hash256 BcryptSha256::compute(std::span<const std::uint8_t> data) const {
  Hash256 out{};
  if (alg_ == nullptr) {
    return out;
  }
  HashStream h(alg_, object_size_);
  if (!h.ok() || !h.update(data.data(), data.size()) || !h.finish(out)) {
    out.fill(0);
  }
  return out;
}

std::unique_ptr<mf3::core::ISha256Stream> BcryptSha256::create_stream() const {
  return std::make_unique<BcryptStream>(alg_, object_size_);
}

mf3::core::Result<FileDigest> BcryptSha256::hash_file(const std::filesystem::path& file) const {
  if (alg_ == nullptr) {
    return fail(Errc::NotFound);
  }
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(file, ec);
  if (ec) {
    return fail(Errc::NotFound);
  }
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    return fail(Errc::NotFound);
  }
  HashStream h(alg_, object_size_);
  if (!h.ok()) {
    return fail(Errc::NotFound);
  }
  std::vector<std::uint8_t> chunk(kChunkBytes);
  std::uintmax_t total = 0;
  while (in) {
    in.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
    const auto got = static_cast<std::size_t>(in.gcount());
    if (got == 0) {
      break;
    }
    if (!h.update(chunk.data(), got)) {
      return fail(Errc::NotFound);
    }
    total += got;
  }
  if (in.bad() || total != size) {
    return fail(Errc::NotFound);
  }
  FileDigest out;
  out.size = size;
  if (!h.finish(out.sha256)) {
    return fail(Errc::NotFound);
  }
  return out;
}

}  // namespace mf3::bridge
