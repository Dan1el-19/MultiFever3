#include <catch2/catch_test_macros.hpp>

#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mf3/core/net/byte_io.hpp"
#include "mod_sync_fixture.hpp"

using namespace mf3::core;
using mf3::test::FakeSha;
using mf3::test::MapIndex;
using mf3::test::package;

namespace {

ModSyncManifest sample() {
  MapIndex index;
  index.add(package("mf3_bridge_1", 1, 1));
  index.add(package("urbangames_no_costs_1", 1, 2));
  index.add(package("alpha_1", 4, 3));
  index.add(package("dlc_a", 1, 5));
  HostManifestRequest r;
  r.mp_version = "0.1.0";
  r.mods = {HostMod{"mf3_bridge_1", ModKind::MpSelf, ""},
            HostMod{"urbangames_no_costs_1", ModKind::BuiltIn, ""},
            HostMod{"alpha_1", ModKind::ModHub, "6422905"}};
  r.dlcs = {"dlc_a"};
  r.mod_params = {SyncModParams{"", {{"map.size", 2}, {"advancedOptions.cargoIncome", 3}}},
                  SyncModParams{"alpha_1", {{"speed", -1}}}};
  const FakeSha sha;
  BuildOutcome out = build_host_manifest(sha, index, r);
  REQUIRE(out.ok());
  return out.manifest;
}

bool same(const ModSyncManifest& a, const ModSyncManifest& b) {
  const auto ea = encode_manifest(a);
  const auto eb = encode_manifest(b);
  return ea.has_value() && eb.has_value() && *ea == *eb;
}

}  // namespace

TEST_CASE("manifest round trip", "[modsync][codec]") {
  const ModSyncManifest m = sample();
  const auto bytes = encode_manifest(m);
  REQUIRE(bytes.has_value());
  const auto back = decode_manifest(*bytes);
  REQUIRE(back.has_value());
  CHECK(same(m, *back));
  CHECK(back->mods[2].modhub_mod_id == 6422905U);
  CHECK(back->mod_params[0].values[0].first == "advancedOptions.cargoIncome");
  CHECK(back->mod_params[1].values[0].second == -1);
  CHECK(back->mp_digest == m.mp_digest);
  CHECK(back->mods[0].content_hash == m.mods[0].content_hash);
}

TEST_CASE("manifest bytes: layout is frozen", "[modsync][codec]") {
  ModSyncManifest m;
  m.mp_version = "v";
  m.mp_digest = mf3::test::filled(0xAA);
  m.dlcs = {SyncDlc{"d", 7}};
  SyncMod mod;
  mod.id = "m";
  mod.kind = ModKind::ModHub;
  mod.modhub_mod_id = 0x0102;
  mod.revision = 3;
  mod.total_size = 0x0A0B;
  mod.file_count = 5;
  mod.content_hash = mf3::test::filled(0xBB);
  m.mods = {mod};
  m.mod_params = {SyncModParams{"m", {{"k", -2}}}};
  const auto bytes = encode_manifest(m);
  REQUIRE(bytes.has_value());

  Bytes expect;
  ByteWriter w(expect);
  w.u32(1);  // protocol
  w.u32(1);  // capabilities: modhub_sync
  w.string("v");
  w.hash(mf3::test::filled(0xAA));
  w.u32(1);
  w.string("d");
  w.u32(7);
  w.u32(1);
  w.string("m");
  w.u8(2);  // ModHub
  w.u64(0x0102);
  w.u32(3);
  w.u64(0x0A0B);
  w.u32(5);
  w.hash(mf3::test::filled(0xBB));
  w.u32(1);
  w.string("m");
  w.u32(1);
  w.string("k");
  w.u64(static_cast<std::uint64_t>(-2));
  CHECK(*bytes == expect);
  // the first bytes are plain little-endian
  CHECK((*bytes)[0] == 1);
  CHECK((*bytes)[1] == 0);
}

TEST_CASE("manifest encoding refuses a non-canonical manifest", "[modsync][codec]") {
  ModSyncManifest m = sample();
  std::swap(m.mod_params[0], m.mod_params[1]);
  CHECK(encode_manifest(m).error() == Errc::BadValue);
  canonicalize(m);
  CHECK(encode_manifest(m).has_value());
}

TEST_CASE("manifest decoding: truncation at every length fails cleanly", "[modsync][codec]") {
  const auto bytes = encode_manifest(sample());
  REQUIRE(bytes.has_value());
  for (std::size_t n = 0; n < bytes->size(); ++n) {
    const auto r = decode_manifest(std::span<const std::uint8_t>(bytes->data(), n));
    REQUIRE_FALSE(r.has_value());
  }
}

TEST_CASE("manifest decoding: trailing bytes are refused", "[modsync][codec]") {
  Bytes bytes = *encode_manifest(sample());
  bytes.push_back(0);
  CHECK(decode_manifest(bytes).error() == Errc::TrailingBytes);
}

TEST_CASE("manifest decoding: a mutated byte never crashes and never yields an invalid manifest",
          "[modsync][codec]") {
  const Bytes bytes = *encode_manifest(sample());
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    for (const std::uint8_t flip : {std::uint8_t{0x01}, std::uint8_t{0x80}, std::uint8_t{0xFF}}) {
      Bytes mutated = bytes;
      mutated[i] = static_cast<std::uint8_t>(mutated[i] ^ flip);
      const auto r = decode_manifest(mutated);
      if (r.has_value()) {
        CHECK(validate_manifest(*r).has_value());
      }
    }
  }
}

TEST_CASE("manifest decoding: hostile counts are bounded before any allocation",
          "[modsync][codec]") {
  Bytes b;
  ByteWriter w(b);
  w.u32(1);
  w.u32(1);
  w.string("v");
  w.hash(Hash256{});
  w.u32(0);
  w.u32(0xFFFFFFFFU);  // mod_count, no bytes behind it
  CHECK(decode_manifest(b).error() == Errc::TooLarge);

  b.clear();
  ByteWriter w2(b);
  w2.u32(1);
  w2.u32(1);
  w2.string("v");
  w2.hash(Hash256{});
  w2.u32(0);
  w2.u32(4000);  // within the limit, but the bytes are not there
  CHECK(decode_manifest(b).error() == Errc::Truncated);

  Bytes huge(kMaxManifestBytes + 1, 0);
  CHECK(decode_manifest(huge).error() == Errc::TooLarge);
}

TEST_CASE("manifest decoding enforces the structural rules", "[modsync][codec]") {
  const auto encode_unchecked = [](const ModSyncManifest& m) {
    // writes the manifest the way a hostile host would: without validate_manifest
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
    for (const SyncMod& x : m.mods) {
      w.string(x.id);
      w.u8(static_cast<std::uint8_t>(x.kind));
      w.u64(x.modhub_mod_id);
      w.u32(x.revision);
      w.u64(x.total_size);
      w.u32(x.file_count);
      w.hash(x.content_hash);
    }
    w.u32(0);
    return out;
  };

  ModSyncManifest m = sample();
  m.mod_params.clear();
  REQUIRE(decode_manifest(encode_unchecked(m)).has_value());

  ModSyncManifest dup = m;
  dup.mods[1].id = dup.mods[0].id;
  CHECK(decode_manifest(encode_unchecked(dup)).error() == Errc::BadValue);

  ModSyncManifest hub_without_id = m;
  hub_without_id.mods[2].modhub_mod_id = 0;
  CHECK(decode_manifest(encode_unchecked(hub_without_id)).error() == Errc::BadValue);

  ModSyncManifest dlc_in_mods = m;
  dlc_in_mods.mods[1].kind = ModKind::Dlc;
  CHECK(decode_manifest(encode_unchecked(dlc_in_mods)).error() == Errc::BadValue);

  ModSyncManifest zero_hash = m;
  zero_hash.mods[0].content_hash = Hash256{};
  CHECK(decode_manifest(encode_unchecked(zero_hash)).error() == Errc::BadValue);

  ModSyncManifest bad_kind = m;
  bad_kind.mods[0].kind = static_cast<ModKind>(9);
  CHECK(decode_manifest(encode_unchecked(bad_kind)).error() == Errc::BadValue);
}

TEST_CASE("status round trip", "[modsync][codec]") {
  ModSyncStatus s;
  s.state = SyncState::Failed;
  s.completed = 3;
  s.total = 9;
  s.active_mod = "alpha_1";
  s.issues = {SyncIssue{SyncError::HashMismatch, "alpha_1", 0},
              SyncIssue{SyncError::ModhubNotLoggedIn, "", 4}};
  const auto bytes = encode_status(s);
  REQUIRE(bytes.has_value());
  const auto back = decode_status(*bytes);
  REQUIRE(back.has_value());
  CHECK(*back == s);

  for (std::size_t n = 0; n < bytes->size(); ++n) {
    CHECK_FALSE(decode_status(std::span<const std::uint8_t>(bytes->data(), n)).has_value());
  }
  Bytes extra = *bytes;
  extra.push_back(1);
  CHECK(decode_status(extra).error() == Errc::TrailingBytes);

  Bytes bad_state = *bytes;
  bad_state[0] = 9;
  CHECK(decode_status(bad_state).error() == Errc::BadValue);

  ModSyncStatus bad_code = s;
  bad_code.issues[0].code = static_cast<SyncError>(0);
  CHECK(encode_status(bad_code).error() == Errc::BadValue);
}

TEST_CASE("manifest of 70 mods stays small", "[modsync][codec]") {
  MapIndex index;
  HostManifestRequest r;
  r.mp_version = "0.1.0";
  for (int i = 0; i < 70; ++i) {
    const std::string id = "some_author_mod_name_" + std::to_string(i) + "_1";
    index.add(package(id, 1, static_cast<std::uint8_t>(i + 1)));
    r.mods.push_back(HostMod{id, ModKind::ModHub, std::to_string(1000000 + i)});
  }
  const FakeSha sha;
  const BuildOutcome out = build_host_manifest(sha, index, r);
  REQUIRE(out.ok());
  const auto bytes = encode_manifest(out.manifest);
  REQUIRE(bytes.has_value());
  CHECK(bytes->size() < 16U * 1024U);
  CHECK(bytes->size() >
        4096U);  // does not fit the pre-handshake frame: it must travel after HELLO_ACCEPT
}
