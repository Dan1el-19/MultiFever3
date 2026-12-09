// Wire messages of the lobby phase (docs/PROTOCOL.md §3.1, docs/MOD_SYNC.md §5): MOD_MANIFEST
// (0x000B), MOD_SYNC_STATUS (0x000C) and LOBBY_START (0x000D). The payload layouts of the first
// two are the ones of mod_sync_codec.hpp; these tests check the framing around them.

#include <catch2/catch_test_macros.hpp>

#include "mf3/core/modset/mod_sync_codec.hpp"
#include "mf3/core/net/frame.hpp"
#include "mf3/core/net/protocol.hpp"

using namespace mf3::core;

namespace {

Hash256 filled(std::uint8_t v) {
  Hash256 h{};
  h.fill(v);
  return h;
}

ModSyncManifest sample_manifest() {
  ModSyncManifest m;
  m.mp_version = "0.1.0";
  m.mp_digest = filled(0x5A);
  m.dlcs = {SyncDlc{"dlc_a", 1}};
  m.mods = {SyncMod{.id = "mf3_bridge_1",
                    .kind = ModKind::MpSelf,
                    .revision = 1,
                    .total_size = 300,
                    .file_count = 2,
                    .content_hash = filled(0x01)},
            SyncMod{.id = "alpha_1",
                    .kind = ModKind::ModHub,
                    .modhub_mod_id = 6422905,
                    .revision = 4,
                    .total_size = 1234,
                    .file_count = 2,
                    .content_hash = filled(0x02)}};
  m.mod_params = {SyncModParams{"alpha_1", {{"speed", 2}}}};
  return m;
}

}  // namespace

TEST_CASE("lobby message types are known and numbered 0x000B..0x000D", "[protocol][lobby]") {
  CHECK(static_cast<std::uint16_t>(MsgType::ModManifest) == 0x000B);
  CHECK(static_cast<std::uint16_t>(MsgType::ModSyncStatus) == 0x000C);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbyStart) == 0x000D);
  CHECK(is_known_msg_type(0x000B));
  CHECK(is_known_msg_type(0x000C));
  CHECK(is_known_msg_type(0x000D));
  CHECK_FALSE(is_known_msg_type(0x000E));
}

TEST_CASE("MOD_MANIFEST payload is exactly encode_manifest bytes", "[protocol][lobby]") {
  const ModSyncManifest manifest = sample_manifest();
  const auto expected = encode_manifest(manifest);
  REQUIRE(expected.has_value());

  ModManifestMsg msg;
  msg.manifest = manifest;
  const auto payload = encode_payload(msg);
  REQUIRE(payload.has_value());
  CHECK(*payload == *expected);

  const auto back = ModManifestMsg::decode(*payload);
  REQUIRE(back.has_value());
  const auto again = encode_manifest(back->manifest);
  REQUIRE(again.has_value());
  CHECK(*again == *expected);
}

TEST_CASE("MOD_MANIFEST decode is strict", "[protocol][lobby]") {
  const auto bytes = encode_manifest(sample_manifest());
  REQUIRE(bytes.has_value());

  SECTION("every strict prefix fails") {
    for (std::size_t n = 0; n < bytes->size(); ++n) {
      REQUIRE_FALSE(ModManifestMsg::decode(std::span<const std::uint8_t>(*bytes).first(n)));
    }
  }
  SECTION("a trailing byte fails") {
    Bytes longer = *bytes;
    longer.push_back(0);
    CHECK_FALSE(ModManifestMsg::decode(longer).has_value());
  }
  SECTION("empty payload fails") { CHECK_FALSE(ModManifestMsg::decode({}).has_value()); }
}

TEST_CASE("MOD_MANIFEST encode refuses a non-canonical manifest", "[protocol][lobby]") {
  ModSyncManifest manifest = sample_manifest();
  manifest.dlcs = {SyncDlc{"b", 1}, SyncDlc{"a", 1}};  // must be ascending by id
  ModManifestMsg msg;
  msg.manifest = manifest;
  CHECK_FALSE(encode_payload(msg).has_value());
}

TEST_CASE("MOD_SYNC_STATUS payload is exactly encode_status bytes", "[protocol][lobby]") {
  ModSyncStatus status;
  status.state = SyncState::Failed;
  status.completed = 3;
  status.total = 7;
  status.active_mod = "alpha_1";
  status.issues = {SyncIssue{SyncError::HashMismatch, "alpha_1", 0},
                   SyncIssue{SyncError::ModhubNotLoggedIn, "", 2}};
  const auto expected = encode_status(status);
  REQUIRE(expected.has_value());

  ModSyncStatusMsg msg;
  msg.status = status;
  const auto payload = encode_payload(msg);
  REQUIRE(payload.has_value());
  CHECK(*payload == *expected);

  const auto back = ModSyncStatusMsg::decode(*payload);
  REQUIRE(back.has_value());
  CHECK(back->status == status);
  CHECK(*back == msg);

  for (std::size_t n = 0; n < payload->size(); ++n) {
    REQUIRE_FALSE(ModSyncStatusMsg::decode(std::span<const std::uint8_t>(*payload).first(n)));
  }
  Bytes longer = *payload;
  longer.push_back(0);
  CHECK_FALSE(ModSyncStatusMsg::decode(longer).has_value());
}

TEST_CASE("LOBBY_START has an empty payload", "[protocol][lobby]") {
  const auto payload = encode_payload(LobbyStart{});
  REQUIRE(payload.has_value());
  CHECK(payload->empty());
  CHECK(LobbyStart::decode(*payload).has_value());
  const Bytes one{0};
  CHECK(LobbyStart::decode(one).error() == Errc::TrailingBytes);
}

TEST_CASE("lobby messages travel in established frames", "[protocol][lobby]") {
  ModManifestMsg msg;
  msg.manifest = sample_manifest();
  const auto frame = encode_message(msg);
  REQUIRE(frame.has_value());

  FrameDecoder d;
  d.set_phase(Phase::Established);
  d.feed(*frame);
  const auto r = d.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->has_value());
  CHECK((*r)->header.msg_type == MsgType::ModManifest);
  CHECK(ModManifestMsg::decode((*r)->payload).has_value());
}
