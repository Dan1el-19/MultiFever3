#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "mf3/core/net/protocol.hpp"
#include "mf3/net/framed_connection.hpp"
#include "mf3/net/memory_transport.hpp"

using namespace mf3::core;
using namespace mf3::net;

TEST_CASE("framed connection prioritizes Control > Lockstep > Bulk without breaking frame bounds",
          "[net][framed]") {
  InMemoryNetwork net;
  auto [a_stream, b_stream] = net.create_link(LinkConfig{.max_send_bytes = 12});

  FramedConnection sender(std::move(a_stream));
  FramedConnection receiver(std::move(b_stream));
  sender.set_phase(Phase::Established);
  receiver.set_phase(Phase::Established);

  // Enqueue a Bulk frame first and partially flush it (so it becomes active on the wire).
  ResyncChunk first_bulk;
  first_bulk.transfer_id = 1;
  first_bulk.byte_offset = 0;
  first_bulk.data.assign(32, 0xAB);
  REQUIRE(sender.send_message(Priority::Bulk, first_bulk).has_value());

  // Enqueue another Bulk, a Lockstep, and a Control frame before flushing the rest.
  ResyncChunk second_bulk;
  second_bulk.transfer_id = 1;
  second_bulk.byte_offset = 32;
  second_bulk.data.assign(16, 0xCD);
  REQUIRE(sender.send_message(Priority::Bulk, second_bulk).has_value());
  REQUIRE(sender.send_message(Priority::Lockstep, TickDone{7, 10}).has_value());
  REQUIRE(sender.send_message(Priority::Control, HeartbeatPing{999}).has_value());

  // Flush completely across fragmented partial sends.
  REQUIRE(sender.flush().has_value());
  REQUIRE_FALSE(sender.has_pending_writes());

  REQUIRE(receiver.pump_incoming().has_value());
  std::vector<MsgType> order;
  while (auto fr = receiver.poll_frame()) {
    REQUIRE(fr->has_value());
    order.push_back((*fr)->header.msg_type);
  }

  // Since nothing was flushed before all 4 were enqueued, Control goes first,
  // then Lockstep, then the two Bulk frames in FIFO order.
  REQUIRE(order == std::vector<MsgType>{MsgType::HeartbeatPing, MsgType::TickDone,
                                        MsgType::ResyncChunk, MsgType::ResyncChunk});
}

TEST_CASE("framed connection finishes an in-progress Bulk frame before switching to Control",
          "[net][framed]") {
  InMemoryNetwork net;
  // Backpressure: allow only 8 bytes per send call.
  auto [a_stream, b_stream] = net.create_link(LinkConfig{.max_send_bytes = 8});

  // Custom stream wrapper that pauses after one send call to verify mid-frame atomicity.
  class SingleStepTransport final : public ITransport {
   public:
    explicit SingleStepTransport(std::unique_ptr<ITransport> inner) : inner_(std::move(inner)) {}
    Result<std::size_t> send(std::span<const std::uint8_t> data) override {
      if (budget == 0) {
        return std::size_t{0};
      }
      const auto n = inner_->send(data.first(std::min(data.size(), budget)));
      if (n) {
        budget -= *n;
      }
      return n;
    }
    Result<std::size_t> receive(std::span<std::uint8_t> buf) override {
      return inner_->receive(buf);
    }
    void shutdown_write() noexcept override { inner_->shutdown_write(); }
    [[nodiscard]] bool is_open() const noexcept override { return inner_->is_open(); }
    void close() noexcept override { inner_->close(); }
    std::size_t budget = 0;

   private:
    std::unique_ptr<ITransport> inner_;
  };

  auto step_stream = std::make_unique<SingleStepTransport>(std::move(a_stream));
  auto* step_ptr = step_stream.get();

  FramedConnection sender(std::move(step_stream));
  FramedConnection receiver(std::move(b_stream));
  sender.set_phase(Phase::Established);
  receiver.set_phase(Phase::Established);

  ResyncChunk chunk;
  chunk.transfer_id = 1;
  chunk.byte_offset = 0;
  chunk.data.assign(24, 0x55);
  REQUIRE(sender.send_message(Priority::Bulk, chunk).has_value());

  // Send only the first 10 bytes of the Bulk frame.
  step_ptr->budget = 10;
  REQUIRE(sender.flush().has_value());
  REQUIRE(sender.has_pending_writes());

  // Now enqueue Control and Lockstep frames, then release the budget.
  REQUIRE(sender.send_message(Priority::Lockstep, TickDone{1, 1}).has_value());
  REQUIRE(sender.send_message(Priority::Control, HeartbeatPing{123}).has_value());

  step_ptr->budget = 10000;
  REQUIRE(sender.flush().has_value());
  REQUIRE(receiver.pump_incoming().has_value());

  std::vector<MsgType> order;
  while (auto fr = receiver.poll_frame()) {
    REQUIRE(fr->has_value());
    order.push_back((*fr)->header.msg_type);
  }
  // In-flight Bulk frame completes intact first, then Control preempts Lockstep.
  REQUIRE(order ==
          std::vector<MsgType>{MsgType::ResyncChunk, MsgType::HeartbeatPing, MsgType::TickDone});
}

TEST_CASE("close_gracefully flushes queued Disconnect frame before closing transport",
          "[net][framed]") {
  InMemoryNetwork net;
  auto [a_stream, b_stream] = net.create_link();

  class PacedStream final : public ITransport {
   public:
    explicit PacedStream(std::unique_ptr<ITransport> inner) : inner_(std::move(inner)) {}
    Result<std::size_t> send(std::span<const std::uint8_t> data) override {
      if (allow_bytes == 0) {
        return std::size_t{0};
      }
      const auto n = inner_->send(data.first(std::min(data.size(), allow_bytes)));
      if (n) {
        allow_bytes -= *n;
      }
      return n;
    }
    Result<std::size_t> receive(std::span<std::uint8_t> buf) override {
      return inner_->receive(buf);
    }
    void shutdown_write() noexcept override { inner_->shutdown_write(); }
    [[nodiscard]] bool is_open() const noexcept override { return inner_->is_open(); }
    void close() noexcept override { inner_->close(); }
    std::size_t allow_bytes = 0;

   private:
    std::unique_ptr<ITransport> inner_;
  };

  auto paced = std::make_unique<PacedStream>(std::move(a_stream));
  auto* paced_ptr = paced.get();

  FramedConnection sender(std::move(paced));
  FramedConnection receiver(std::move(b_stream));
  sender.set_phase(Phase::Established);
  receiver.set_phase(Phase::Established);

  REQUIRE(sender.send_message(Priority::Control, Disconnect{DisconnectReason::Normal, "bye"})
              .has_value());
  sender.close_gracefully(100, 500);
  // Transport stays open while queued bytes are still draining.
  REQUIRE(sender.is_open());
  REQUIRE(sender.is_closing());
  REQUIRE(sender.close_state() == CloseState::DrainingWrites);
  REQUIRE(sender.send_message(Priority::Control, HeartbeatPing{1}).error() == Errc::Closed);

  // Drip 6 bytes at a time until writes finish -> transitions to AwaitingEof (shutdown_write sent).
  while (sender.close_state() == CloseState::DrainingWrites) {
    paced_ptr->allow_bytes = 6;
    REQUIRE(sender.flush(110).has_value());
  }
  REQUIRE_FALSE(sender.has_pending_writes());
  REQUIRE(sender.close_state() == CloseState::AwaitingEof);
  REQUIRE(sender.is_open());

  // Receiver gets the complete Disconnect frame and then sees peer FIN (Errc::Closed).
  REQUIRE(receiver.pump_incoming().error() == Errc::Closed);
  const auto fr = receiver.poll_frame();
  REQUIRE(fr.has_value());
  REQUIRE(fr->has_value());
  REQUIRE((*fr)->header.msg_type == MsgType::Disconnect);
  const auto disc = Disconnect::decode((*fr)->payload);
  REQUIRE(disc.has_value());
  REQUIRE(disc->reason == DisconnectReason::Normal);
  REQUIRE(disc->message == "bye");

  // Once receiver closes its side, sender drains peer EOF and closes transport cleanly.
  receiver.close_immediately();
  REQUIRE(sender.flush(120).has_value());
  REQUIRE_FALSE(sender.is_open());
  REQUIRE(sender.close_state() == CloseState::Closed);
}

TEST_CASE("close_gracefully enforces eof_timeout_ms when peer never sends EOF", "[net][framed]") {
  InMemoryNetwork net;
  auto [a_stream, b_stream] = net.create_link();

  FramedConnection sender(std::move(a_stream));
  FramedConnection receiver(std::move(b_stream));
  sender.set_phase(Phase::Established);
  receiver.set_phase(Phase::Established);

  REQUIRE(sender.send_message(Priority::Control, Disconnect{DisconnectReason::Normal, "bye"})
              .has_value());
  sender.close_gracefully(1000, 200);
  REQUIRE(sender.close_state() == CloseState::AwaitingEof);
  REQUIRE(sender.is_open());

  // Peer sends unread bytes and keeps its side open past eof_timeout_ms.
  REQUIRE(receiver.send_message(Priority::Control, HeartbeatPing{1}).has_value());
  REQUIRE(receiver.flush().has_value());

  REQUIRE(sender.flush(1150).has_value());
  REQUIRE(sender.is_open());
  REQUIRE(sender.close_state() == CloseState::AwaitingEof);

  REQUIRE(sender.flush(1200).has_value());
  REQUIRE_FALSE(sender.is_open());
  REQUIRE(sender.close_state() == CloseState::Closed);
}
