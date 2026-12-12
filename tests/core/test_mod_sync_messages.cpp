// Wire messages of the lobby phase (docs/PROTOCOL.md §3.1, docs/MOD_SYNC.md §5): MOD_MANIFEST
// (0x000B), MOD_SYNC_STATUS (0x000C), LOBBY_START (0x000D), LOBBY_STATE (0x000E) and LOBBY_READY
// (0x000F), and the lobby save transfer LOBBY_SAVE_* (0x0010..0x0014, D-128). The payload layouts
// of the first two are the ones of mod_sync_codec.hpp; these tests check the framing around them
// and the layouts of the last two.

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

TEST_CASE("lobby message types are known and numbered 0x000B..0x000F", "[protocol][lobby]") {
  CHECK(static_cast<std::uint16_t>(MsgType::ModManifest) == 0x000B);
  CHECK(static_cast<std::uint16_t>(MsgType::ModSyncStatus) == 0x000C);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbyStart) == 0x000D);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbyState) == 0x000E);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbyReady) == 0x000F);
  for (std::uint16_t t = 0x000B; t <= 0x000F; ++t) {
    CHECK(is_known_msg_type(t));
  }
  CHECK(is_known_msg_type(0x0010));  // LOBBY_SAVE_REQ (D-128)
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

namespace {

LobbyStateMsg sample_lobby_state() {
  LobbyStateMsg m;
  m.save_name = "Lakeside 1900";
  m.save_sha256 = filled(0xC3);
  LobbyPlayer host;
  host.client_id = 0;
  host.player_name = "Host";
  host.ready = true;
  host.status.state = SyncState::Ready;
  LobbyPlayer join;
  join.client_id = 1;
  join.player_name = "Join";
  join.status.state = SyncState::Failed;
  join.status.completed = 1;
  join.status.total = 3;
  join.status.active_mod = "alpha_1";
  join.status.issues = {SyncIssue{SyncError::HashMismatch, "alpha_1", 0}};
  join.issue_count = 20;  // cut by the host to the issues carried here
  m.players = {host, join};
  return m;
}

}  // namespace

TEST_CASE("LOBBY_STATE round-trips and rejects every truncation", "[protocol][lobby]") {
  const LobbyStateMsg msg = sample_lobby_state();
  const auto payload = encode_payload(msg);
  REQUIRE(payload.has_value());
  const auto back = LobbyStateMsg::decode(*payload);
  REQUIRE(back.has_value());
  CHECK(*back == msg);

  for (std::size_t n = 0; n < payload->size(); ++n) {
    REQUIRE_FALSE(LobbyStateMsg::decode(std::span<const std::uint8_t>(*payload).first(n)));
  }
  Bytes longer = *payload;
  longer.push_back(0);
  CHECK(LobbyStateMsg::decode(longer).error() == Errc::TrailingBytes);

  const auto frame = encode_message(msg);
  REQUIRE(frame.has_value());
  FrameDecoder d;
  d.set_phase(Phase::Established);
  d.feed(*frame);
  const auto r = d.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->has_value());
  CHECK((*r)->header.msg_type == MsgType::LobbyState);
}

TEST_CASE("LOBBY_STATE encoder refuses what the decoder would refuse", "[protocol][lobby]") {
  LobbyStateMsg msg = sample_lobby_state();
  msg.save_name.assign(kMaxLobbySaveName + 1, 'x');
  CHECK_FALSE(encode_payload(msg).has_value());

  msg = sample_lobby_state();
  msg.players[1].player_name.assign(kMaxPlayerName + 1, 'x');
  CHECK_FALSE(encode_payload(msg).has_value());

  msg = sample_lobby_state();
  msg.players[1].status.issues.assign(kMaxLobbyIssuesPerPlayer + 1,
                                      SyncIssue{SyncError::HashMismatch, "a", 0});
  CHECK_FALSE(encode_payload(msg).has_value());

  msg = sample_lobby_state();
  msg.players.assign(kMaxLobbyPlayers + 1, msg.players[0]);
  CHECK_FALSE(encode_payload(msg).has_value());
}

TEST_CASE("LOBBY_STATE decoder checks counts, flags and the issue total", "[protocol][lobby]") {
  LobbyStateMsg msg = sample_lobby_state();
  msg.players[1].issue_count = 0;  // fewer than the issues carried
  auto payload = encode_payload(msg);
  REQUIRE(payload.has_value());
  CHECK(LobbyStateMsg::decode(*payload).error() == Errc::BadValue);

  // A player count above the limit fails before any allocation.
  Bytes huge;
  ByteWriter w(huge);
  w.string("s");
  w.hash(filled(1));
  w.u32(static_cast<std::uint32_t>(kMaxLobbyPlayers + 1));
  CHECK(LobbyStateMsg::decode(huge).error() == Errc::TooLarge);

  // The ready flag must be 0 or 1: client_id(4), name "Host"(2+4), then the flag.
  payload = encode_payload(sample_lobby_state());
  REQUIRE(payload.has_value());
  const std::size_t flag_at = 2 + 13 + 32 + 4 + 4 + 2 + 4;
  REQUIRE((*payload)[flag_at] == 1);
  (*payload)[flag_at] = 2;
  CHECK(LobbyStateMsg::decode(*payload).error() == Errc::BadValue);
}

TEST_CASE("LOBBY_READY is one strict boolean byte", "[protocol][lobby]") {
  for (const bool ready : {false, true}) {
    const auto payload = encode_payload(LobbyReady{.ready = ready});
    REQUIRE(payload.has_value());
    REQUIRE(payload->size() == 1);
    const auto back = LobbyReady::decode(*payload);
    REQUIRE(back.has_value());
    CHECK(back->ready == ready);
  }
  CHECK(LobbyReady::decode(Bytes{2}).error() == Errc::BadValue);
  CHECK(LobbyReady::decode(Bytes{}).error() == Errc::Truncated);
  CHECK(LobbyReady::decode(Bytes{1, 0}).error() == Errc::TrailingBytes);
}

// ---- Lobby save transfer (D-128) --------------------------------------------

TEST_CASE("lobby save message types are known and numbered 0x0010..0x0014",
          "[protocol][lobbysave]") {
  CHECK(static_cast<std::uint16_t>(MsgType::LobbySaveReq) == 0x0010);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbySaveStart) == 0x0011);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbySaveChunk) == 0x0012);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbySaveEnd) == 0x0013);
  CHECK(static_cast<std::uint16_t>(MsgType::LobbySaveAbort) == 0x0014);
  for (std::uint16_t t = 0x0010; t <= 0x0014; ++t) {
    CHECK(is_known_msg_type(t));
  }
  CHECK_FALSE(is_known_msg_type(0x0015));
}

namespace {

template <class T>
T round_trip(const T& msg, std::size_t expected_size) {
  const auto payload = encode_payload(msg);
  REQUIRE(payload.has_value());
  CHECK(payload->size() == expected_size);
  const auto back = T::decode(*payload);
  REQUIRE(back.has_value());
  CHECK(*back == msg);
  // Every strict prefix is truncated, one more byte is trailing.
  for (std::size_t n = 0; n < payload->size(); ++n) {
    const Bytes prefix(payload->begin(), payload->begin() + static_cast<std::ptrdiff_t>(n));
    CHECK_FALSE(T::decode(prefix).has_value());
  }
  Bytes longer = *payload;
  longer.push_back(0);
  CHECK(T::decode(longer).error() == Errc::TrailingBytes);
  return *back;
}

}  // namespace

TEST_CASE("LOBBY_SAVE_REQ, START, END and ABORT round-trip", "[protocol][lobbysave]") {
  (void)round_trip(LobbySaveReq{.save_sha256 = filled(0xC3)}, 32);
  (void)round_trip(LobbySaveStart{.transfer_id = 7,
                                  .codec = ResyncCodec::ZstdFrame,
                                  .uncompressed_bytes = 123456789,
                                  .save_sha256 = filled(0xC3)},
                   8 + 1 + 8 + 32);
  (void)round_trip(
      LobbySaveEnd{.transfer_id = 7, .compressed_bytes = 4242, .save_sha256 = filled(0xC3)},
      8 + 8 + 32);
  for (std::uint8_t e = 1; e <= kMaxLobbySaveError; ++e) {
    (void)round_trip(LobbySaveAbort{.transfer_id = 7, .error = static_cast<LobbySaveError>(e)}, 9);
    CHECK_FALSE(lobby_save_error_name(static_cast<LobbySaveError>(e)).empty());
  }
}

TEST_CASE("LOBBY_SAVE_CHUNK round-trips and bounds its data", "[protocol][lobbysave]") {
  LobbySaveChunk chunk{.transfer_id = 3, .byte_offset = 65536, .data = Bytes{1, 2, 3, 4, 5}};
  const auto back = round_trip(chunk, 8 + 8 + 4 + 5);
  CHECK(back.data == chunk.data);

  chunk.data.assign(kMaxResyncChunk, 0xAB);
  const auto full = encode_payload(chunk);
  REQUIRE(full.has_value());
  CHECK(LobbySaveChunk::decode(*full).has_value());
  chunk.data.push_back(0);
  const auto over = encode_payload(chunk);
  REQUIRE(over.has_value());
  CHECK_FALSE(LobbySaveChunk::decode(*over).has_value());

  // An empty chunk is refused by the decoder.
  chunk.data.clear();
  const auto empty = encode_payload(chunk);
  REQUIRE(empty.has_value());
  CHECK_FALSE(LobbySaveChunk::decode(*empty).has_value());
}

TEST_CASE("lobby save decoders refuse a bad codec or error code", "[protocol][lobbysave]") {
  auto start = encode_payload(LobbySaveStart{.transfer_id = 1, .uncompressed_bytes = 10});
  REQUIRE(start.has_value());
  (*start)[8] = 2;  // codec
  CHECK(LobbySaveStart::decode(*start).error() == Errc::BadValue);

  auto abort = encode_payload(LobbySaveAbort{.transfer_id = 1, .error = LobbySaveError::Timeout});
  REQUIRE(abort.has_value());
  (*abort)[8] = 0;
  CHECK(LobbySaveAbort::decode(*abort).error() == Errc::BadValue);
  (*abort)[8] = static_cast<std::uint8_t>(kMaxLobbySaveError + 1);
  CHECK(LobbySaveAbort::decode(*abort).error() == Errc::BadValue);
}
