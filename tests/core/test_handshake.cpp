#include <catch2/catch_test_macros.hpp>
#include <memory>

#include "../support/buffered_sha256_stream.hpp"
#include "../support/loopback_transport.hpp"
#include "mf3/core/net/handshake.hpp"

using namespace mf3::core;

namespace {

Hash256 filled(std::uint8_t v) {
  Hash256 h{};
  h.fill(v);
  return h;
}

HostHandshakeConfig host_config() {
  HostHandshakeConfig c;
  c.game_build = 40444;
  c.hook_set_sha256 = filled(1);
  c.mod_set_sha256 = filled(2);
  c.save_sha256 = filled(3);
  c.max_clients = 3;
  return c;
}

HelloReq matching_hello() {
  HelloReq h;
  h.game_build = 40444;
  h.mf3_version = 0x000100;
  h.hook_set_sha256 = filled(1);
  h.mod_set_sha256 = filled(2);
  h.save_sha256 = filled(3);
  h.player_name = "Ala";
  return h;
}

// Not a real hash: folds the input into 32 bytes. Enough to check what is hashed.
class FakeSha final : public ISha256 {
 public:
  [[nodiscard]] Hash256 compute(std::span<const std::uint8_t> data) const override {
    Hash256 h{};
    for (std::size_t i = 0; i < data.size(); ++i) {
      h[i % h.size()] = static_cast<std::uint8_t>(h[i % h.size()] * 31U + data[i] + 1U);
    }
    return h;
  }

  [[nodiscard]] std::unique_ptr<ISha256Stream> create_stream() const override {
    return std::make_unique<mf3::test::BufferedSha256Stream>(*this);
  }
};

}  // namespace

TEST_CASE("first frame classification", "[handshake]") {
  FrameHeader h;
  h.msg_type = MsgType::HelloReq;
  REQUIRE(classify_first_frame(h) == FirstFrameAction::Proceed);
  h.proto_ver = 9;
  REQUIRE(classify_first_frame(h) == FirstFrameAction::RejectProtoMismatch);
  h.proto_ver = kProtoVersion;
  h.msg_type = MsgType::CmdSubmit;
  REQUIRE(classify_first_frame(h) == FirstFrameAction::Close);
}

TEST_CASE("check_hello accepts a matching client", "[handshake]") {
  REQUIRE_FALSE(check_hello(matching_hello(), host_config(), 0).has_value());
  REQUIRE_FALSE(check_hello(matching_hello(), host_config(), 2).has_value());
}

TEST_CASE("check_hello rejects with the documented reason and order", "[handshake]") {
  auto cfg = host_config();
  auto hello = matching_hello();

  SECTION("server full") { REQUIRE(check_hello(hello, cfg, 3) == RejectReason::ServerFull); }
  SECTION("game build") {
    hello.game_build = 1;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BuildMismatch);
  }
  SECTION("hook set") {
    hello.hook_set_sha256 = filled(9);
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::HookHashMismatch);
  }
  SECTION("mod set") {
    hello.mod_set_sha256 = filled(9);
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::ModMismatch);
  }
  SECTION("save hash") {
    hello.save_sha256 = filled(9);
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::SaveMismatch);
  }
  SECTION("session in progress") {
    cfg.session_in_progress = true;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::SessionInProgress);
  }
  SECTION("max_clients is clamped to kMaxPeersInHello for 4 KiB pre-handshake") {
    cfg.max_clients = static_cast<std::uint32_t>(kMaxPeersInHello) + 10U;
    REQUIRE_FALSE(
        check_hello(hello, cfg, static_cast<std::uint32_t>(kMaxPeersInHello) - 1U).has_value());
    REQUIRE(check_hello(hello, cfg, static_cast<std::uint32_t>(kMaxPeersInHello)) ==
            RejectReason::ServerFull);
  }
  SECTION("fail-closed host rejects before anything else") {
    cfg.fail_closed = true;
    hello.game_build = 1;
    REQUIRE(check_hello(hello, cfg, 99) == RejectReason::FailClosed);
  }
  SECTION("bad player names") {
    hello.player_name = "";
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BadHandshake);
    hello.player_name = "a\nb";
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BadHandshake);
    hello.player_name = std::string(65, 'x');
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BadHandshake);
  }
  SECTION("build is checked before hooks, hooks before mods") {
    hello.game_build = 1;
    hello.hook_set_sha256 = filled(9);
    hello.mod_set_sha256 = filled(9);
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BuildMismatch);
    hello.game_build = 40444;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::HookHashMismatch);
  }
}

TEST_CASE("unknown client_caps bits are ignored", "[handshake]") {
  auto hello = matching_hello();
  hello.client_caps = ~kCapModhubSync;  // every bit except the lobby capability
  REQUIRE_FALSE(check_hello(hello, host_config(), 0).has_value());
}

TEST_CASE("a lobby client skips the mod set and save checks, not the earlier ones", "[handshake]") {
  HostHandshakeConfig cfg = host_config();
  cfg.lobby_available = true;
  auto hello = matching_hello();
  hello.client_caps = kCapModhubSync;
  hello.mod_set_sha256 = filled(0xEE);
  hello.save_sha256 = Hash256{};
  REQUIRE_FALSE(check_hello(hello, cfg, 0).has_value());

  SECTION("game build") {
    hello.game_build += 1;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::BuildMismatch);
  }
  SECTION("hook set") {
    hello.hook_set_sha256 = filled(0xEF);
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::HookHashMismatch);
  }
  SECTION("server full") {
    REQUIRE(check_hello(hello, cfg, cfg.max_clients) == RejectReason::ServerFull);
  }
  SECTION("session in progress") {
    cfg.session_in_progress = true;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::SessionInProgress);
  }
  SECTION("host without a manifest") {
    cfg.lobby_available = false;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::FailClosed);
  }
  SECTION("lobby already started") {
    cfg.lobby_closed = true;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::SessionInProgress);
  }
  SECTION("a client without the bit is checked as before") {
    hello.client_caps = 0;
    REQUIRE(check_hello(hello, cfg, 0) == RejectReason::ModMismatch);
  }
}

TEST_CASE("a reject from a host with another proto_ver is a protocol mismatch", "[handshake]") {
  FrameHeader h;
  h.msg_type = MsgType::HelloReject;
  h.proto_ver = 2;
  REQUIRE(effective_reject_reason(h, HelloReject{RejectReason::ServerFull, ""}) ==
          RejectReason::ProtoMismatch);
  h.proto_ver = kProtoVersion;
  REQUIRE(effective_reject_reason(h, HelloReject{RejectReason::ServerFull, ""}) ==
          RejectReason::ServerFull);
}

TEST_CASE("hook set hash ignores order and covers build, version and ids", "[handshake]") {
  const FakeSha sha;
  const std::vector<std::string> a = {"sim_tick", "api_cmd", "makeseed"};
  const std::vector<std::string> b = {"makeseed", "sim_tick", "api_cmd"};
  const auto ha = hook_set_hash(sha, 1, 2, a);
  REQUIRE(ha.has_value());
  REQUIRE(*ha == *hook_set_hash(sha, 1, 2, b));
  REQUIRE(*ha != *hook_set_hash(sha, 2, 2, a));
  REQUIRE(*ha != *hook_set_hash(sha, 1, 3, a));
  const std::vector<std::string> fewer = {"sim_tick", "api_cmd"};
  REQUIRE(*ha != *hook_set_hash(sha, 1, 2, fewer));

  const std::vector<std::string> dup = {"a", "a"};
  REQUIRE(hook_set_hash(sha, 1, 2, dup).error() == Errc::BadValue);
}

TEST_CASE("mod set hash ignores order and covers every field", "[handshake]") {
  const FakeSha sha;
  const ModFileEntry x{"mods/a/mod.lua", 10, filled(1)};
  const ModFileEntry y{"mods/b/res.lua", 20, filled(2)};
  const std::vector<ModFileEntry> ab = {x, y};
  const std::vector<ModFileEntry> ba = {y, x};
  const auto h = mod_set_hash(sha, ab);
  REQUIRE(h.has_value());
  REQUIRE(*h == *mod_set_hash(sha, ba));

  auto changed_size = ab;
  changed_size[0].size = 11;
  REQUIRE(*h != *mod_set_hash(sha, changed_size));
  auto changed_content = ab;
  changed_content[1].content_sha256 = filled(3);
  REQUIRE(*h != *mod_set_hash(sha, changed_content));
  auto renamed = ab;
  renamed[0].path = "mods/a/other.lua";
  REQUIRE(*h != *mod_set_hash(sha, renamed));

  const std::vector<ModFileEntry> dup = {x, x};
  REQUIRE(mod_set_hash(sha, dup).error() == Errc::BadValue);
}

TEST_CASE("handshake over a fragmented loopback connection", "[handshake]") {
  auto [client_t, host_t] = mf3::test::LoopbackTransport::make_pair();
  client_t->max_send = 5;   // force partial writes
  host_t->max_receive = 3;  // and tiny reads

  // Client -> host: HELLO_REQ.
  const auto hello_frame =
      encode_message(matching_hello(), FrameLimits{}.pre_handshake_max_payload);
  REQUIRE(hello_frame.has_value());
  std::span<const std::uint8_t> pending(*hello_frame);
  while (!pending.empty()) {
    const auto n = client_t->send(pending);
    REQUIRE(n.has_value());
    pending = pending.subspan(*n);
  }

  // Host: decode in small reads, classify, check, answer.
  FrameDecoder dec;  // pre-handshake limits
  std::optional<Frame> got;
  while (!got) {
    std::array<std::uint8_t, 64> buf{};
    const auto n = host_t->receive(buf);
    REQUIRE(n.has_value());
    REQUIRE(*n > 0);
    dec.feed(std::span<const std::uint8_t>(buf).first(*n));
    if (auto r = dec.poll()) {
      REQUIRE(r->has_value());
      got = std::move(**r);
    }
  }
  REQUIRE(classify_first_frame(got->header) == FirstFrameAction::Proceed);
  const auto req = HelloReq::decode(got->payload);
  REQUIRE(req.has_value());
  REQUIRE(req->player_name == "Ala");
  REQUIRE_FALSE(check_hello(*req, host_config(), 0).has_value());

  HelloAccept accept;
  accept.client_id = 1;
  accept.world_session_nonce = 77;
  const auto reply = encode_message(accept);
  REQUIRE(reply.has_value());
  REQUIRE(host_t->send(*reply).has_value());
  dec.set_phase(Phase::Established);

  // Client: read the answer.
  FrameDecoder client_dec;
  client_dec.set_phase(Phase::Established);
  std::array<std::uint8_t, 256> buf{};
  const auto n = client_t->receive(buf);
  REQUIRE(n.has_value());
  client_dec.feed(std::span<const std::uint8_t>(buf).first(*n));
  const auto r = client_dec.poll();
  REQUIRE(r.has_value());
  REQUIRE(r->has_value());
  REQUIRE((*r)->header.msg_type == MsgType::HelloAccept);
  const auto back = HelloAccept::decode((*r)->payload);
  REQUIRE(back.has_value());
  REQUIRE(*back == accept);
}

TEST_CASE("loopback reports Closed after the peer closes", "[handshake]") {
  auto [a, b] = mf3::test::LoopbackTransport::make_pair();
  a->close();
  std::array<std::uint8_t, 8> buf{};
  REQUIRE(b->receive(buf).error() == Errc::Closed);
  REQUIRE(b->send(buf).error() == Errc::Closed);
}
