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

TEST_CASE("tcp listener supports dual-stack [::] (with IPv4 fallback) and non-blocking connect",
          "[net][tcp]") {
  auto listener_res = TcpListener::bind("[::]", 0);
  REQUIRE(listener_res.has_value());
  auto listener = std::move(*listener_res);
  REQUIRE(listener->is_open());
  REQUIRE(listener->local_port() != 0);

  // No pending client -> accept() returns nullopt and keeps listener open.
  const auto empty_acc = listener->accept();
  REQUIRE(empty_acc.has_value());
  REQUIRE_FALSE(empty_acc->has_value());
  REQUIRE(listener->is_open());

  // IPv4 client always succeeds (via dual-stack IPV6_V6ONLY=0 or IPv4 fallback).
  auto v4_client_res = TcpStream::connect("127.0.0.1", listener->local_port(), 1000);
  REQUIRE(v4_client_res.has_value());
  auto v4_client = std::move(*v4_client_res);
  REQUIRE(v4_client->tcp_nodelay_enabled());

  std::unique_ptr<TcpStream> v4_server;
  for (int i = 0; i < 100 && v4_server == nullptr; ++i) {
    auto acc = listener->accept();
    REQUIRE(acc.has_value());
    if (acc->has_value()) {
      v4_server = std::move(**acc);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(v4_server != nullptr);

  // If the host OS enabled dual-stack IPv6, an IPv6 client must also connect to the same listener.
  if (listener->is_dual_stack()) {
    auto v6_client_res = TcpStream::connect("[::1]", listener->local_port(), 1000);
    REQUIRE(v6_client_res.has_value());
    auto v6_client = std::move(*v6_client_res);
    REQUIRE(v6_client->tcp_nodelay_enabled());

    std::unique_ptr<TcpStream> v6_server;
    for (int i = 0; i < 100 && v6_server == nullptr; ++i) {
      auto acc = listener->accept();
      REQUIRE(acc.has_value());
      if (acc->has_value()) {
        v6_server = std::move(**acc);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(v6_server != nullptr);
  }

  // Closing the listener makes accept() report Closed; connecting to that port fails promptly.
  const std::uint16_t closed_port = listener->local_port();
  listener->close();
  REQUIRE_FALSE(listener->is_open());
  REQUIRE(listener->accept().error() == Errc::Closed);

  const auto refused = TcpStream::connect("127.0.0.1", closed_port, 250);
  REQUIRE_FALSE(refused.has_value());
}

TEST_CASE("tcp close_gracefully half-closes write side and drains to peer EOF without RST",
          "[net][tcp]") {
  auto listener_res = TcpListener::bind("127.0.0.1", 0);
  REQUIRE(listener_res.has_value());
  auto listener = std::move(*listener_res);

  auto client_res = TcpStream::connect("127.0.0.1", listener->local_port(), 1000);
  REQUIRE(client_res.has_value());
  std::unique_ptr<TcpStream> server_stream;
  for (int i = 0; i < 100 && server_stream == nullptr; ++i) {
    auto acc = listener->accept();
    REQUIRE(acc.has_value());
    if (acc->has_value()) {
      server_stream = std::move(**acc);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(server_stream != nullptr);

  FramedConnection server(std::move(server_stream));
  FramedConnection client(std::move(*client_res));
  server.set_phase(Phase::Established);
  client.set_phase(Phase::Established);

  // Client sends unread bytes right before server initiates graceful close —
  // closing without shutdown(SD_SEND/SHUT_WR) + EOF drain could RST the peer.
  REQUIRE(client.send_message(Priority::Control, HeartbeatPing{42}).has_value());
  REQUIRE(client.flush().has_value());
  std::this_thread::sleep_for(std::chrono::milliseconds(10));

  REQUIRE(server.send_message(Priority::Control, Disconnect{DisconnectReason::Kicked, "bye"})
              .has_value());
  server.close_gracefully(0, 1000);
  REQUIRE(server.close_state() == CloseState::AwaitingEof);
  REQUIRE(server.is_open());

  // Client reads the complete Disconnect frame and then observes peer EOF.
  bool got_disconnect = false;
  bool saw_eof = false;
  for (int i = 0; i < 100 && !(got_disconnect && saw_eof); ++i) {
    const auto pump_res = client.pump_incoming();
    while (auto fr = client.poll_frame()) {
      REQUIRE(fr->has_value());
      if ((*fr)->header.msg_type == MsgType::Disconnect) {
        const auto d = Disconnect::decode((*fr)->payload);
        REQUIRE(d.has_value());
        REQUIRE(d->reason == DisconnectReason::Kicked);
        REQUIRE(d->message == "bye");
        got_disconnect = true;
      }
    }
    if (!pump_res && pump_res.error() == Errc::Closed) {
      saw_eof = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(got_disconnect);
  REQUIRE(saw_eof);

  // Once client closes its socket, server drains EOF and closes cleanly.
  client.close_immediately();
  for (int i = 0; i < 100 && server.is_open(); ++i) {
    (void)server.flush(static_cast<std::uint64_t>(i));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE_FALSE(server.is_open());
  REQUIRE(server.close_state() == CloseState::Closed);
}
