#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>

#include "mf3/bridge/bcrypt_sha256.hpp"
#include "temp_token.hpp"

using namespace mf3::bridge;
using namespace mf3::core;
namespace fs = std::filesystem;

namespace {

std::string hex(const Hash256& h) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  for (const std::uint8_t b : h) {
    out.push_back(kDigits[b >> 4]);
    out.push_back(kDigits[b & 15]);
  }
  return out;
}

std::string pattern(std::size_t n) {
  std::string s(n, '\0');
  for (std::size_t i = 0; i < n; ++i) {
    s[i] = static_cast<char>((i * 131U + (i >> 8)) & 0xFFU);
  }
  return s;
}

class TempFile {
 public:
  explicit TempFile(const std::string& content) {
    static unsigned counter = 0;
    path_ = fs::temp_directory_path() / ("mf3_bcrypt_test_" + mf3::test::process_token() + "_" +
                                              std::to_string(++counter) + ".bin");
    std::ofstream(path_, std::ios::binary)
        .write(content.data(), static_cast<std::streamsize>(content.size()));
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;
  ~TempFile() {
    std::error_code ec;
    fs::remove(path_, ec);
  }
  [[nodiscard]] const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

Hash256 one_shot(const BcryptSha256& sha, const std::string& s) {
  return sha.compute(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()));
}

}  // namespace

TEST_CASE("BCrypt SHA-256 known answers", "[bcrypt]") {
  const BcryptSha256 sha;
  REQUIRE(sha.available());
  REQUIRE(hex(one_shot(sha, "")) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  REQUIRE(hex(one_shot(sha, "abc")) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  REQUIRE(hex(one_shot(sha, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE("streaming file hash equals the one-shot hash across chunk boundaries", "[bcrypt]") {
  const BcryptSha256 sha;
  REQUIRE(sha.available());
  for (const std::size_t n : {std::size_t{0}, std::size_t{1}, std::size_t{4095},
                              BcryptSha256::kChunkBytes - 1, BcryptSha256::kChunkBytes,
                              BcryptSha256::kChunkBytes + 1, 3 * BcryptSha256::kChunkBytes + 17}) {
    INFO(n);
    const std::string content = pattern(n);
    const TempFile f(content);
    const auto d = sha.hash_file(f.path());
    REQUIRE(d.has_value());
    REQUIRE(d->size == n);
    REQUIRE(d->sha256 == one_shot(sha, content));
  }
}

TEST_CASE("create_stream matches compute() for uneven chunking and known answers", "[bcrypt]") {
  const BcryptSha256 sha;
  REQUIRE(sha.available());

  // Known answer: "abc", fed one byte at a time.
  {
    const std::string abc = "abc";
    auto stream = sha.create_stream();
    REQUIRE(stream != nullptr);
    for (const char c : abc) {
      const auto byte = static_cast<std::uint8_t>(c);
      stream->update(std::span<const std::uint8_t>(&byte, 1));
    }
    REQUIRE(hex(stream->finalize()) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  }

  // Empty input.
  {
    auto stream = sha.create_stream();
    REQUIRE(hex(stream->finalize()) ==
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  }

  // Several different chunk sizes over the same buffer equal the one-shot hash.
  const std::string content = pattern(100003);
  const Hash256 expected = one_shot(sha, content);
  const auto* base = reinterpret_cast<const std::uint8_t*>(content.data());
  for (const std::size_t step : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{4093},
                                 std::size_t{65536}, content.size()}) {
    INFO(step);
    auto stream = sha.create_stream();
    for (std::size_t off = 0; off < content.size(); off += step) {
      const std::size_t n = std::min(step, content.size() - off);
      stream->update(std::span<const std::uint8_t>(base + off, n));
    }
    REQUIRE(stream->finalize() == expected);
  }
}

TEST_CASE("an unreadable file is NotFound", "[bcrypt]") {
  const BcryptSha256 sha;
  REQUIRE(sha.hash_file(fs::temp_directory_path() / "mf3_bcrypt_missing.bin").error() ==
          Errc::NotFound);
  REQUIRE(sha.hash_file(fs::temp_directory_path()).error() == Errc::NotFound);  // a directory
}
