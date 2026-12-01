#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <vector>

#include "mf3/net/codec.hpp"

using namespace mf3::net;

namespace {

Hash256 make_hash(std::uint8_t seed) {
  Hash256 h{};
  for (std::size_t i = 0; i < h.size(); ++i) {
    h[i] = static_cast<std::uint8_t>(seed + i * 7U);
  }
  return h;
}

void require_roundtrip_and_strict(const Message& msg) {
  const auto encoded = encode_packet(msg);
  REQUIRE(encoded.has_value());
  REQUIRE(encoded->size() >= kPacketHeaderSize);

  const auto decoded = decode_packet(*encoded);
  REQUIRE(decoded.has_value());
  REQUIRE(decoded->message == msg);

  // Every truncated prefix must fail with Truncated.
  for (std::size_t cut = 0; cut < encoded->size(); ++cut) {
    const auto bad = decode_packet(std::span<const std::uint8_t>(*encoded).subspan(0, cut));
    REQUIRE_FALSE(bad.has_value());
    REQUIRE(bad.error() == Errc::Truncated);
  }

  // Extra trailing bytes must fail with TrailingBytes.
  Bytes extended = *encoded;
  extended.push_back(0xAA);
  const auto trailing = decode_packet(extended);
  REQUIRE_FALSE(trailing.has_value());
  REQUIRE(trailing.error() == Errc::TrailingBytes);
}

}  // namespace

TEST_CASE("net codec round-trips every message type and rejects truncation or trailing bytes",
          "[net][codec]") {
  const std::vector<Message> cases = {
      HelloReq{
          .game_build = 40444,
          .mf3_version = 0x00010203U,
          .bridge_sha256 = make_hash(1),
          .mod_set_sha256 = make_hash(2),
          .has_local_save = false,
          .save_sha256 = {},
          .player_name = "Alice",
          .client_caps = 0,
      },
      HelloReq{
          .game_build = 40444,
          .mf3_version = 0x00010203U,
          .bridge_sha256 = make_hash(3),
          .mod_set_sha256 = make_hash(4),
          .has_local_save = true,
          .save_sha256 = make_hash(5),
          .player_name = "Bob",
          .client_caps = 0x42,
      },
      HelloAccept{
          .client_id = 7,
          .assigned_company_id = 1,
          .world_session_nonce = 999,
          .lua_seed = 0x4D463321ULL,
          .start_tick = 120,
          .input_delay_ticks = 3,
          .checksum_interval_ticks = 25,
          .tick_rate_hz = 5,
          .sim_speed = 2,
          .paused = true,
          .save_sha256 = make_hash(6),
          .need_save_transfer = true,
          .peers = {PeerInfo{.client_id = 1, .company_id = 1, .player_name = "Alice"}},
      },
      HelloReject{
          .reason = RejectReason::BridgeHashMismatch,
          .host_proto_ver = kProtocolVersion,
          .message = "bridge mismatch",
      },
      HeartbeatPing{.ping_id = 11, .sender_time_ms = 123456},
      HeartbeatPong{.ping_id = 11, .echo_sender_time_ms = 123456, .completed_tick = 42},
      Disconnect{.reason = DisconnectReason::Kicked, .message = "bye"},
      PeerJoined{
          .peer = PeerInfo{.client_id = 3, .company_id = 1, .player_name = "Carol"},
          .join_tick = 88,
      },
      PeerLeft{.client_id = 3, .reason = DisconnectReason::Timeout, .leave_tick = 99},
      JoinReady{
          .world_session_nonce = 777,
          .loaded_save_sha256 = make_hash(9),
          .ok = true,
      },
      SessionStart{
          .world_session_nonce = 777,
          .start_tick = 120,
          .paused = false,
          .sim_speed = 4,
      },
      CmdSubmit{
          .world_session_nonce = 777,
          .client_seq = 5,
          .acting_company_id = 1,
          .command = OpaqueCommand{.cmd_type_tag = 17, .payload = {0xDE, 0xAD, 0xBE, 0xEF}},
      },
      CmdAck{
          .world_session_nonce = 777,
          .client_seq = 5,
          .accepted = true,
          .reject_reason = CmdRejectReason::None,
          .scheduled_tick = 125,
      },
      CmdAck{
          .world_session_nonce = 777,
          .client_seq = 6,
          .accepted = false,
          .reject_reason = CmdRejectReason::PermissionDenied,
          .scheduled_tick = 0,
      },
      TickBundle{
          .world_session_nonce = 777,
          .target_tick = 125,
          .granted_tick = 125,
          .paused = false,
          .sim_speed = 2,
          .cmds =
              {
                  ScheduledCommand{
                      .acting_company_id = 1,
                      .client_id = 2,
                      .client_seq = 5,
                      .command = OpaqueCommand{.cmd_type_tag = 17, .payload = {1, 2, 3}},
                  },
              },
      },
      TickAck{.world_session_nonce = 777, .completed_tick = 125},
      SimControlReq{
          .world_session_nonce = 777,
          .client_seq = 8,
          .action = SimControlAction::SetPause,
          .value = 1,
      },
      SimControlReq{
          .world_session_nonce = 777,
          .client_seq = 9,
          .action = SimControlAction::SetSpeed,
          .value = 4,
      },
      StateChecksum{
          .world_session_nonce = 777,
          .tick = 150,
          .combined_hash = 0x1122334455667788ULL,
          .components =
              {
                  ChecksumComponent{.component_id = 1, .value = 150},
                  ChecksumComponent{.component_id = 2, .value = 500000},
              },
      },
      DesyncNotice{
          .world_session_nonce = 777,
          .tick = 150,
          .diverging_client_id = 2,
          .first_diverging_component_id = 2,
          .host_value = 500000,
          .client_value = 499000,
      },
      SaveTransferStart{
          .transfer_id = 1,
          .new_world_session_nonce = 777,
          .start_tick = 120,
          .total_bytes = 1024,
          .save_sha256 = make_hash(12),
      },
      SaveTransferChunk{
          .transfer_id = 1,
          .byte_offset = 0,
          .data = {0x10, 0x20, 0x30, 0x40},
      },
      SaveTransferEnd{.transfer_id = 1},
  };

  for (const Message& m : cases) {
    require_roundtrip_and_strict(m);
  }
}

TEST_CASE("net codec validates headers, versions and size limits before allocating",
          "[net][codec]") {
  const auto ok_pkt = encode_packet(HeartbeatPing{.ping_id = 1, .sender_time_ms = 2});
  REQUIRE(ok_pkt.has_value());

  SECTION("bad magic") {
    Bytes bad = *ok_pkt;
    bad[0] ^= 0xFFU;
    const auto r = decode_packet(bad);
    REQUIRE_FALSE(r.has_value());
    REQUIRE(r.error() == Errc::BadMagic);
  }

  SECTION("non-zero flags") {
    Bytes bad = *ok_pkt;
    bad[8] = 1;
    const auto r = decode_packet(bad);
    REQUIRE_FALSE(r.has_value());
    REQUIRE(r.error() == Errc::BadFlags);
  }

  SECTION("unknown message type") {
    Bytes bad = *ok_pkt;
    bad[6] = 0xFF;
    bad[7] = 0x7F;
    const auto r = decode_packet(bad);
    REQUIRE_FALSE(r.has_value());
    REQUIRE(r.error() == Errc::UnknownMsgType);
  }

  SECTION("protocol version mismatch enforced vs relaxed") {
    const auto foreign = encode_packet(
        HelloReject{.reason = RejectReason::ProtoMismatch, .host_proto_ver = 9, .message = "old"},
        kMaxPayload, /*proto_ver=*/9);
    REQUIRE(foreign.has_value());

    const auto strict = decode_packet(*foreign, /*enforce_version=*/true);
    REQUIRE_FALSE(strict.has_value());
    REQUIRE(strict.error() == Errc::BadVersion);

    const auto relaxed = decode_packet(*foreign, /*enforce_version=*/false);
    REQUIRE(relaxed.has_value());
    REQUIRE(relaxed->header.proto_ver == 9);
  }

  SECTION("pre-handshake payload limit enforced") {
    HelloReq big;
    big.player_name = "Alice";
    const auto pkt = encode_packet(big, /*max_payload=*/16);
    REQUIRE_FALSE(pkt.has_value());
    REQUIRE(pkt.error() == Errc::TooLarge);
  }

  SECTION("hostile command count rejected without huge allocation") {
    // TickBundle with cmds.count = 0xFFFFFFFF claimed inside a small payload.
    PacketHeader h;
    h.msg_type = MsgType::TickBundle;
    h.payload_len = 8 + 8 + 8 + 1 + 1 + 4;
    const auto head = encode_header(h);
    Bytes pkt(head.begin(), head.end());
    pkt.resize(kPacketHeaderSize + h.payload_len, 0);
    pkt[kPacketHeaderSize + 25] = 1;  // valid sim_speed = 1
    // count = 0xFFFFFFFF
    pkt[kPacketHeaderSize + 26] = 0xFF;
    pkt[kPacketHeaderSize + 27] = 0xFF;
    pkt[kPacketHeaderSize + 28] = 0xFF;
    pkt[kPacketHeaderSize + 29] = 0xFF;

    const auto r = decode_packet(pkt);
    REQUIRE_FALSE(r.has_value());
    REQUIRE(r.error() == Errc::TooLarge);
  }

  SECTION("domain checks reject invalid speed, bool, and inconsistent ack") {
    const auto bad_speed = encode_packet(SimControlReq{
        .world_session_nonce = 1,
        .client_seq = 1,
        .action = SimControlAction::SetSpeed,
        .value = 3,
    });
    REQUIRE(bad_speed.has_value());
    const auto ds = decode_packet(*bad_speed);
    REQUIRE_FALSE(ds.has_value());
    REQUIRE(ds.error() == Errc::BadValue);

    const auto bad_ack = encode_packet(CmdAck{
        .world_session_nonce = 1,
        .client_seq = 1,
        .accepted = false,
        .reject_reason = CmdRejectReason::QueueFull,
        .scheduled_tick = 42,
    });
    REQUIRE(bad_ack.has_value());
    const auto da = decode_packet(*bad_ack);
    REQUIRE_FALSE(da.has_value());
    REQUIRE(da.error() == Errc::BadValue);
  }
}

TEST_CASE("compute_combined_checksum is order-independent and sensitive to changes",
          "[net][codec]") {
  const std::vector<ChecksumComponent> a = {
      {.component_id = 2, .value = 1000},
      {.component_id = 1, .value = 50},
      {.component_id = 3, .value = 99},
  };
  const std::vector<ChecksumComponent> b = {
      {.component_id = 3, .value = 99},
      {.component_id = 1, .value = 50},
      {.component_id = 2, .value = 1000},
  };
  const std::vector<ChecksumComponent> c = {
      {.component_id = 1, .value = 50},
      {.component_id = 2, .value = 1001},
      {.component_id = 3, .value = 99},
  };

  REQUIRE(compute_combined_checksum(a) == compute_combined_checksum(b));
  REQUIRE(compute_combined_checksum(a) != compute_combined_checksum(c));
}
