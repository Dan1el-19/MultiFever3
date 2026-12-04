// The black box on disk (flight_dump.hpp): file names, both files, the worker thread, no
// repeat of an unchanged dump, a failing disk, and the wiring in SyncRuntime::stop.

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fake_add.hpp"
#include "mf3/bridge/flight_dump.hpp"
#include "mf3/bridge/sync_runtime.hpp"
#include "mf3/net/memory_transport.hpp"

using namespace mf3::bridge;
using namespace mf3::bridge::test;

namespace {

struct MemorySink final : IFileSink {
  std::mutex mutex;
  std::map<std::string, std::vector<std::uint8_t>> files;
  std::vector<std::thread::id> writers;
  bool fail = false;

  bool replace(std::string_view name, std::span<const std::uint8_t> data) noexcept override {
    const std::lock_guard lock(mutex);
    writers.push_back(std::this_thread::get_id());
    if (fail) return false;
    files[std::string(name)].assign(data.begin(), data.end());
    return true;
  }
};

mf3::sync::FlightRecorder recorder_with(int ticks, bool with_sums = true) {
  mf3::sync::FlightRecorder rec(42, 0);
  for (int t = 1; t <= ticks; ++t) {
    mf3::core::TickBundle b;
    b.world_session_nonce = 42;
    b.target_tick = static_cast<mf3::core::Tick>(t);
    b.granted_tick = static_cast<mf3::core::Tick>(t);
    rec.record_tick(b);
    if (with_sums) {
      rec.record_sums(static_cast<mf3::core::Tick>(t),
                      {{.sum_id = 3, .value = static_cast<std::uint64_t>(t) * 7}});
    }
  }
  return rec;
}

std::uint32_t ui_thread() noexcept { return 1; }

FlightDumper::LogFn no_log() {
  return [](const std::string&) {};
}

}  // namespace

TEST_CASE("file names carry the pid and the session number", "[flight]") {
  CHECK(flight_binary_name(4120, 1) == "flight_4120_s1.mf3l");
  CHECK(flight_text_name(4120, 1) == "flight_4120_s1.txt");
  CHECK(flight_binary_name(4120, 12) == "flight_4120_s12.mf3l");
  CHECK(flight_text_name(4120, 12) == "flight_4120_s12.txt");
}

TEST_CASE("a later session does not overwrite the files of an earlier one", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 6, no_log());
  const auto first = recorder_with(4);
  const auto second = recorder_with(9);
  CHECK(dumper.write_now(first, "session end", 1));
  // The same content in another session is not "already written".
  CHECK(dumper.write_now(first, "session end", 2));
  CHECK(dumper.write_now(second, "session end", 3));
  dumper.submit(second, "session end", 4);
  dumper.wait_idle();
  for (const char* name :
       {"flight_6_s1.mf3l", "flight_6_s1.txt", "flight_6_s2.mf3l", "flight_6_s2.txt",
        "flight_6_s3.mf3l", "flight_6_s3.txt", "flight_6_s4.mf3l", "flight_6_s4.txt"}) {
    CHECK(sink.files.count(name) == 1);
  }
  const auto one = mf3::sync::FlightRecorder::deserialize(sink.files["flight_6_s1.mf3l"]);
  const auto three = mf3::sync::FlightRecorder::deserialize(sink.files["flight_6_s3.mf3l"]);
  REQUIRE(one);
  REQUIRE(three);
  CHECK(one->records().size() == 4);
  CHECK(three->records().size() == 9);
  CHECK(sink.files.size() == 8);
}

TEST_CASE("submits of different sessions both reach the disk", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 7, no_log());
  for (int n = 1; n <= 5; ++n) {
    dumper.submit(recorder_with(n), "session end", 1);
    dumper.submit(recorder_with(n + 10), "session end", 2);
  }
  dumper.wait_idle();
  REQUIRE(sink.files.count("flight_7_s1.mf3l") == 1);
  REQUIRE(sink.files.count("flight_7_s2.mf3l") == 1);
  const auto two = mf3::sync::FlightRecorder::deserialize(sink.files["flight_7_s2.mf3l"]);
  REQUIRE(two);
  CHECK(two->records().size() >= 11);
}

TEST_CASE("submit writes the binary and the text log from the worker thread", "[flight]") {
  MemorySink sink;
  const auto rec = recorder_with(6);
  {
    FlightDumper dumper(sink, 99, no_log());
    dumper.submit(rec, "test", 1);
    dumper.wait_idle();
    CHECK(dumper.stats().written == 1);
  }
  REQUIRE(sink.files.count("flight_99_s1.mf3l") == 1);
  REQUIRE(sink.files.count("flight_99_s1.txt") == 1);
  // The binary file is exactly what serialize() gives, and reads back.
  const auto expected = rec.serialize();
  REQUIRE(expected);
  CHECK(sink.files["flight_99_s1.mf3l"] == *expected);
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_99_s1.mf3l"]);
  REQUIRE(back);
  CHECK(back->records().size() == 6);
  const std::string text(sink.files["flight_99_s1.txt"].begin(),
                         sink.files["flight_99_s1.txt"].end());
  CHECK(text == rec.format_text());
  // Not on the calling (game) thread.
  REQUIRE_FALSE(sink.writers.empty());
  for (const auto& id : sink.writers) CHECK(id != std::this_thread::get_id());
}

TEST_CASE("a copy is taken: later changes of the recorder do not reach the dump", "[flight]") {
  MemorySink sink;
  auto rec = recorder_with(3);
  FlightDumper dumper(sink, 1, no_log());
  dumper.submit(rec, "test", 1);
  mf3::core::TickBundle more;
  more.target_tick = 4;
  rec.record_tick(more);  // the game goes on recording
  dumper.wait_idle();
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_1_s1.mf3l"]);
  REQUIRE(back);
  CHECK(back->records().size() <= 4);
  CHECK(back->records().size() >= 3);
}

TEST_CASE("an empty recorder writes nothing", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 1, no_log());
  const mf3::sync::FlightRecorder empty(1, 0);
  dumper.submit(empty, "test", 1);
  CHECK_FALSE(dumper.write_now(empty, "test", 1));
  dumper.wait_idle();
  CHECK(sink.files.empty());
}

TEST_CASE("write_now writes on the calling thread, once for the same content", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 5, no_log());
  const auto rec = recorder_with(4);
  CHECK(dumper.write_now(rec, "process exit", 1));
  CHECK(sink.files.count("flight_5_s1.mf3l") == 1);
  CHECK_FALSE(dumper.write_now(rec, "process exit", 1));  // unchanged
  CHECK(dumper.stats().skipped_unchanged == 1);
  CHECK(dumper.stats().written == 1);
  for (const auto& id : sink.writers) CHECK(id == std::this_thread::get_id());

  const auto longer = recorder_with(5);  // the session went on: written again
  CHECK(dumper.write_now(longer, "process exit", 1));
  CHECK(dumper.stats().written == 2);
}

TEST_CASE("a desync note alone is worth a dump", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 5, no_log());
  mf3::sync::FlightRecorder rec(1, 0);
  rec.note_desync(10, 3);
  CHECK(dumper.write_now(rec, "test", 1));
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_5_s1.mf3l"]);
  REQUIRE(back);
  REQUIRE(back->desync().has_value());
  CHECK(back->desync()->tick == 10);
}

TEST_CASE("a failing disk is counted, the dump is retried next time", "[flight]") {
  MemorySink sink;
  sink.fail = true;
  FlightDumper dumper(sink, 5, no_log());
  const auto rec = recorder_with(4);
  CHECK_FALSE(dumper.write_now(rec, "test", 1));
  CHECK(dumper.stats().failed == 1);
  sink.fail = false;
  CHECK(dumper.write_now(rec, "test", 1));  // not mistaken for "already written"
  CHECK(dumper.stats().written == 1);
}

TEST_CASE("the newest submit wins", "[flight]") {
  MemorySink sink;
  FlightDumper dumper(sink, 8, no_log());
  for (int n = 1; n <= 20; ++n) dumper.submit(recorder_with(n), "test", 1);
  dumper.wait_idle();
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_8_s1.mf3l"]);
  REQUIRE(back);
  CHECK(back->records().size() == 20);
}

TEST_CASE("the runtime hands the black box over when the session stops", "[flight][runtime]") {
  struct Env final : ISyncEnv {
    std::optional<std::int64_t> counter = 1000;
    std::optional<std::int64_t> update_count() noexcept override { return counter; }
    void log(std::string_view) noexcept override {}
    void world_nonce(std::uint64_t) noexcept override {}
  } env;
  FakeOriginal original;
  SyncOptions options;
  options.mode = mf3::bridge::SyncMode::Loopback;
  options.sum_interval_ticks = 5;
  SyncRuntime runtime(std::move(options), env, original, real_read, real_write, ui_thread);
  runtime.set_ui_thread(1);
  MemorySink sink;
  FlightDumper dumper(sink, 77, no_log());
  runtime.set_flight_dumper(&dumper);

  mf3::sync::TimeMs now = 0;
  for (int s = 0; s < 40; ++s) {
    now += 50;
    ++*env.counter;
    runtime.pump(now);
  }
  CHECK(sink.files.empty());  // nothing before the end of the session
  runtime.stop("test");
  dumper.wait_idle();
  REQUIRE(sink.files.count("flight_77_s1.mf3l") == 1);
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_77_s1.mf3l"]);
  REQUIRE(back);
  CHECK_FALSE(back->records().empty());
  bool has_sums = false;
  for (const auto& r : back->records()) has_sums = has_sums || !r.sums.empty();
  CHECK(has_sums);  // the point of the file: the state sums

  runtime.stop("again");  // a second stop does not write again
  dumper.wait_idle();
  CHECK(dumper.stats().written == 1);
}

TEST_CASE("a halted session is dumped with its DESYNC note", "[flight][runtime][pair]") {
  struct Env final : ISyncEnv {
    std::optional<std::int64_t> counter = 1000;
    std::optional<std::int64_t> update_count() noexcept override { return counter; }
    void log(std::string_view) noexcept override {}
    void world_nonce(std::uint64_t) noexcept override {}
  };
  mf3::net::InMemoryNetwork net;
  auto [client_stream, host_stream] =
      net.create_link(mf3::net::LinkConfig{.one_way_latency_ms = 5});
  Env host_env;
  Env join_env;
  join_env.counter = 5000;
  FakeOriginal host_original;
  FakeOriginal join_original;
  SyncOptions h;
  h.mode = mf3::bridge::SyncMode::Host;
  h.intercept = true;
  h.opaque_commands = true;
  h.sum_interval_ticks = 5;
  h.prepared_stream = std::move(host_stream);
  SyncOptions j;
  j.mode = mf3::bridge::SyncMode::Join;
  j.intercept = true;
  j.opaque_commands = true;
  j.sum_interval_ticks = 5;
  j.prepared_stream = std::move(client_stream);
  SyncRuntime host(std::move(h), host_env, host_original, real_read, real_write, ui_thread);
  SyncRuntime join(std::move(j), join_env, join_original, real_read, real_write, ui_thread);
  host.set_ui_thread(1);
  join.set_ui_thread(1);
  MemorySink sink;
  FlightDumper dumper(sink, 11, no_log());
  host.set_flight_dumper(&dumper);

  auto run = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      net.advance_by(50);
      ++*host_env.counter;
      ++*join_env.counter;
      host.pump(net.now_ms());
      join.pump(net.now_ms());
    }
  };
  run(60);
  FakeCall build(52, 1, true, 0x77);
  REQUIRE(host.on_add(build.call()) == mf3::sync::Verdict::Suppress);
  run(200);
  REQUIRE(host.status().state == RuntimeState::Stopped);
  dumper.wait_idle();
  REQUIRE(sink.files.count("flight_11_s1.mf3l") == 1);
  const auto back = mf3::sync::FlightRecorder::deserialize(sink.files["flight_11_s1.mf3l"]);
  REQUIRE(back);
  CHECK(back->desync().has_value());
}

TEST_CASE("the runtime hands the black box over now and then, so a crash leaves a file",
          "[flight][runtime]") {
  struct Env final : ISyncEnv {
    std::optional<std::int64_t> counter = 1000;
    std::optional<std::int64_t> update_count() noexcept override { return counter; }
    void log(std::string_view) noexcept override {}
    void world_nonce(std::uint64_t) noexcept override {}
  } env;
  FakeOriginal original;
  SyncOptions options;
  options.mode = mf3::bridge::SyncMode::Loopback;
  options.sum_interval_ticks = 5;
  options.flight_dump_every_ticks = 20;
  SyncRuntime runtime(std::move(options), env, original, real_read, real_write, ui_thread);
  runtime.set_ui_thread(1);
  MemorySink sink;
  FlightDumper dumper(sink, 31, no_log());
  runtime.set_flight_dumper(&dumper);

  mf3::sync::TimeMs now = 0;
  auto run = [&](int steps) {
    for (int s = 0; s < steps; ++s) {
      now += 50;
      ++*env.counter;
      runtime.pump(now);
    }
  };
  run(10);  // a few ticks: not yet
  dumper.wait_idle();
  CHECK(sink.files.empty());
  // The worker may skip a submit that a newer one replaced, so let it finish between
  // stretches of play: every period then reaches the disk.
  for (int stretch = 0; stretch < 6; ++stretch) {
    run(100);
    dumper.wait_idle();
  }
  REQUIRE(sink.files.count("flight_31_s1.mf3l") == 1);
  CHECK(runtime.status().state == RuntimeState::Running);  // the session was not touched
  const auto written = dumper.stats().written;
  CHECK(written >= 2);
  CHECK(written < 20);  // every 20 ticks, not every pump

  // The game is closing: written on the calling thread, once for the same content.
  run(30);
  dumper.wait_idle();
  runtime.dump_flight_now("game closing");
  CHECK(sink.writers.back() == std::this_thread::get_id());
}

TEST_CASE("no periodic dump when switched off", "[flight][runtime]") {
  struct Env final : ISyncEnv {
    std::optional<std::int64_t> counter = 1000;
    std::optional<std::int64_t> update_count() noexcept override { return counter; }
    void log(std::string_view) noexcept override {}
    void world_nonce(std::uint64_t) noexcept override {}
  } env;
  FakeOriginal original;
  SyncOptions options;
  options.mode = mf3::bridge::SyncMode::Loopback;
  options.flight_dump_every_ticks = 0;
  SyncRuntime runtime(std::move(options), env, original, real_read, real_write, ui_thread);
  runtime.set_ui_thread(1);
  MemorySink sink;
  FlightDumper dumper(sink, 32, no_log());
  runtime.set_flight_dumper(&dumper);
  mf3::sync::TimeMs now = 0;
  for (int s = 0; s < 100; ++s) {
    now += 50;
    ++*env.counter;
    runtime.pump(now);
  }
  dumper.wait_idle();
  CHECK(sink.files.empty());
}
