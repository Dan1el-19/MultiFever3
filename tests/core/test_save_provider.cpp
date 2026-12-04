#include <catch2/catch_test_macros.hpp>
#include <string>

#include "mf3/core/sync/save_provider.hpp"

using namespace mf3::core;

namespace {

Hash256 make_hash(std::uint8_t tag) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(tag * 17U + i);
  }
  return h;
}

class DefaultHostLoadProvider final : public ISaveProvider {
 public:
  Result<void> begin_capture(std::uint64_t, Tick, WorldNonce) override { return {}; }
  Result<std::optional<SaveMetadata>> poll_capture(std::uint64_t) override {
    return std::optional<SaveMetadata>{std::nullopt};
  }
  Result<std::unique_ptr<ISaveReader>> open_reader(std::uint64_t) override {
    return fail(Errc::NotFound);
  }
  Result<std::unique_ptr<ISaveWriter>> begin_receive(std::uint64_t, const SaveMetadata&,
                                                     WorldNonce) override {
    return fail(Errc::NotFound);
  }
};

class OverriddenHostLoadProvider final : public ISaveProvider {
 public:
  Result<void> begin_capture(std::uint64_t, Tick, WorldNonce) override { return {}; }
  Result<std::optional<SaveMetadata>> poll_capture(std::uint64_t) override {
    return std::optional<SaveMetadata>{std::nullopt};
  }
  Result<void> begin_host_load(std::uint64_t tid, const SaveMetadata& meta,
                               WorldNonce nonce) override {
    began_tid = tid;
    began_nonce = nonce;
    expected = meta;
    polls_left = 2;
    return {};
  }
  Result<std::optional<Hash256>> poll_host_load(std::uint64_t tid,
                                                const SaveMetadata& meta) override {
    if (tid != began_tid || meta != expected) {
      return fail(Errc::BadValue);
    }
    if (polls_left > 0) {
      --polls_left;
      return std::optional<Hash256>{std::nullopt};
    }
    return std::optional<Hash256>{meta.save_sha256};
  }
  Result<std::unique_ptr<ISaveReader>> open_reader(std::uint64_t) override {
    return fail(Errc::NotFound);
  }
  Result<std::unique_ptr<ISaveWriter>> begin_receive(std::uint64_t, const SaveMetadata&,
                                                     WorldNonce) override {
    return fail(Errc::NotFound);
  }

  std::uint64_t began_tid = 0;
  WorldNonce began_nonce = 0;
  SaveMetadata expected{};
  int polls_left = 0;
};

}  // namespace

TEST_CASE("is_valid_save_stem accepts safe ASCII names and rejects traversal or non-ASCII",
          "[save_provider]") {
  CHECK(is_valid_save_stem("mf3_resync_1234_1"));
  CHECK(is_valid_save_stem("a-Z_09"));
  CHECK(is_valid_save_stem(std::string(kMaxSaveStemLength, 'a')));

  CHECK_FALSE(is_valid_save_stem(""));
  CHECK_FALSE(is_valid_save_stem(std::string(kMaxSaveStemLength + 1, 'a')));
  CHECK_FALSE(is_valid_save_stem("../escape"));
  CHECK_FALSE(is_valid_save_stem("sub/name"));
  CHECK_FALSE(is_valid_save_stem("sub\\name"));
  CHECK_FALSE(is_valid_save_stem("name.sav"));
  CHECK_FALSE(is_valid_save_stem("with space"));
  CHECK_FALSE(is_valid_save_stem("zapis_\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87"));
}

TEST_CASE("format_resync_save_stem produces canonical valid ASCII stems", "[save_provider]") {
  const std::string a = format_resync_save_stem(42, 1);
  const std::string b = format_resync_save_stem(42, 2);
  const std::string c = format_resync_save_stem(99, 1);
  CHECK(a == "mf3_resync_42_1");
  CHECK(is_valid_save_stem(a));
  CHECK(is_valid_save_stem(b));
  CHECK(is_valid_save_stem(c));
  CHECK(a != b);
  CHECK(a != c);
}

TEST_CASE("ISaveProvider default vs overridden B1 begin_host_load/poll_host_load",
          "[save_provider]") {
  const SaveMetadata meta{
      .start_tick = 120,
      .uncompressed_bytes = 4096,
      .save_sha256 = make_hash(9),
  };

  DefaultHostLoadProvider def;
  REQUIRE(def.begin_host_load(1, meta, 500).has_value());
  const auto def_poll = def.poll_host_load(1, meta);
  REQUIRE(def_poll.has_value());
  REQUIRE(def_poll->has_value());
  CHECK(**def_poll == meta.save_sha256);

  OverriddenHostLoadProvider custom;
  REQUIRE(custom.begin_host_load(7, meta, 999).has_value());
  CHECK(custom.began_tid == 7);
  CHECK(custom.began_nonce == 999);
  const auto p1 = custom.poll_host_load(7, meta);
  REQUIRE(p1.has_value());
  CHECK_FALSE(p1->has_value());
  const auto p2 = custom.poll_host_load(7, meta);
  REQUIRE(p2.has_value());
  CHECK_FALSE(p2->has_value());
  const auto p3 = custom.poll_host_load(7, meta);
  REQUIRE(p3.has_value());
  REQUIRE(p3->has_value());
  CHECK(**p3 == meta.save_sha256);
  CHECK(custom.poll_host_load(8, meta).error() == Errc::BadValue);
}
