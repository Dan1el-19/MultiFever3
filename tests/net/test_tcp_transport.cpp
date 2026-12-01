#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

#include "mf3/core/net/protocol.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/session.hpp"
#include "mf3/net/tcp_transport.hpp"

using namespace mf3::core;
using namespace mf3::net;

namespace {

Hash256 make_hash(std::uint8_t v) {
  Hash256 h{};
  h.fill(v);
  return h;
}

}  // namespace

TEST_CASE("tcp transport sets TCP_NODELAY and runs a real loopback handshake and lockstep tick",
          "[net][tcp]") {
  auto listener_res = TcpListener::bind("127.0.0.1", 0);
  REQUIRE(listener_res.has_value());
  auto listener = std::move(*listener_res);
  REQUIRE(listener->local_port() != 0);

  auto client_stream_res = TcpStream::connect("127.0.0.1", listener->local_port());
  REQUIRE(client_stream_res.has_value());
  auto client_stream = std::move(*client_stream_res);
  REQUIRE(client_stream->tcp_nodelay_enabled());

  std::unique_ptr<TcpStream> server_stream;
  for (int attempt = 0; attempt < 100 && server_stream == nullptr; ++attempt) {
    auto acc = listener->accept();
    REQUIRE(acc.has_value());
    if (acc->has_value()) {
      server_stream = std::move(**acc);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(server_stream != nullptr);
  REQUIRE(server_stream->tcp_nodelay_enabled());

  HostConfig hcfg;
  hcfg.game_build = 40444;
  hcfg.mf3_version = 0x000100;
  hcfg.hook_set_sha256 = make_hash(1);
  hcfg.mod_set_sha256 = make_hash(2);
  hcfg.save_sha256 = make_hash(3);
  hcfg.input_delay_ticks = 1;
  LockstepHost host(hcfg);

  ClientConfig ccfg;
  ccfg.game_build = 40444;
  ccfg.mf3_version = 0x000100;
  ccfg.hook_set_sha256 = make_hash(1);
  ccfg.mod_set_sha256 = make_hash(2);
  ccfg.save_sha256 = make_hash(3);
  ccfg.player_name = "LoopbackClient";
  LockstepClient client(std::move(client_stream), ccfg);

  TimeMs now = 0;
  REQUIRE(host.accept_connection(std::move(server_stream), now).has_value());
  REQUIRE(client.start(now).has_value());

  for (int i = 0; i < 100 && client.state() != ClientState::LoadingSave; ++i) {
    now += 10;
    host.poll(now);
    client.poll(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  REQUIRE(client.state() == ClientState::LoadingSave);
  REQUIRE(client.notify_save_loaded(hcfg.save_sha256, true).has_value());

  for (int i = 0; i < 100 && client.state() != ClientState::Running; ++i) {
    now += 10;
    host.poll(now);
    client.poll(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  REQUIRE(client.state() == ClientState::Running);

  // Send one opaque command over real TCP and execute two ticks.
  REQUIRE(client
              .submit_command(
                  1, OpaqueCommand{CmdKind::NativeCmd, {0xDE, 0xAD, 0xBE, 0xEF}, std::nullopt})
              .has_value());
  for (int i = 0; i < 50; ++i) {
    now += 5;
    host.poll(now);
    client.poll(now);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  const auto b0 = host.advance_tick();
  REQUIRE(b0.has_value());
  const auto b1 = host.advance_tick();
  REQUIRE(b1.has_value());
  REQUIRE(b1->cmds.size() == 1);
  REQUIRE(b1->cmds[0].cmd_data == Bytes{0xDE, 0xAD, 0xBE, 0xEF});

  int client_ticks = 0;
  for (int i = 0; i < 100 && client_ticks < 2; ++i) {
    now += 5;
    host.poll(now);
    client.poll(now);
    while (client.can_execute_next_tick()) {
      const auto cb = client.consume_next_tick();
      REQUIRE(cb.has_value());
      if (cb->target_tick == 1) {
        REQUIRE(cb->cmds.size() == 1);
        REQUIRE(cb->cmds[0].cmd_data == Bytes{0xDE, 0xAD, 0xBE, 0xEF});
      }
      ++client_ticks;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  REQUIRE(client_ticks == 2);
}
