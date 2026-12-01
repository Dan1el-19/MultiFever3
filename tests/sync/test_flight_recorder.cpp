#include <catch2/catch_test_macros.hpp>
#include <fstream>
#include <iterator>
#include <string>

#include "golden_record.hpp"
#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/ports.hpp"

using namespace mf3::sync;
using namespace mf3::core;

namespace {

TickBundle bundle(Tick t, bool paused = false, std::uint8_t speed = 1) {
  TickBundle b;
  b.world_session_nonce = 7;
  b.target_tick = t;
  b.granted_tick = t;
  b.paused = paused;
  b.sim_speed = speed;
  return b;
}

BundleCmd cmd(ClientId client, std::uint64_t seq, Bytes data) {
  return BundleCmd{.acting_company_id = 1,
                   .client_id = client,
                   .client_seq = seq,
                   .cmd_kind = CmdKind::ApiCmd,
                   .cmd_data = std::move(data)};
}

}  // namespace

TEST_CASE("ring keeps only the newest ticks", "[sync][recorder]") {
  FlightRecorder rec(7, 3);
  for (Tick t = 0; t < 10; ++t) {
    rec.record_tick(bundle(t));
  }
  REQUIRE(rec.records().size() == 3);
  CHECK(rec.records().front().bundle.target_tick == 7);
  CHECK(rec.records().back().bundle.target_tick == 9);
  CHECK_FALSE(rec.record_sums(2, {{.sum_id = 1, .value = 5}}));  // already out of the ring
  CHECK(rec.record_sums(8, {{.sum_id = 1, .value = 5}}));
}

TEST_CASE("capacity 0 keeps everything", "[sync][recorder]") {
  FlightRecorder rec(7, 0);
  for (Tick t = 0; t < 1000; ++t) {
    rec.record_tick(bundle(t));
  }
  CHECK(rec.records().size() == 1000);
}

TEST_CASE("serialize and deserialize round trip", "[sync][recorder]") {
  FlightRecorder rec(7, 0);
  auto b = bundle(0);
  b.cmds.push_back(cmd(0, 1, {1, 2, 3}));
  b.cmds.push_back(cmd(2, 9, Bytes(5000, 0xAB)));
  rec.record_tick(b);
  rec.record_tick(bundle(1, true, 2));
  REQUIRE(rec.record_sums(1, {{.sum_id = kLaneFinance, .value = 100},
                              {.sum_id = kLaneExecDigest, .value = 0xDEADBEEFCAFEULL}}));
  rec.note_desync(1, kLaneFinance);

  const auto bytes = rec.serialize();
  REQUIRE(bytes.has_value());
  const auto back = FlightRecorder::deserialize(*bytes);
  REQUIRE(back.has_value());
  CHECK(back->nonce() == 7);
  CHECK(back->records() == rec.records());
  CHECK(back->desync() == rec.desync());
}

TEST_CASE("deserialize rejects damaged input without crashing", "[sync][recorder]") {
  FlightRecorder rec(7, 0);
  auto b = bundle(0);
  b.cmds.push_back(cmd(1, 1, {1, 2, 3}));
  rec.record_tick(b);
  rec.record_sums(0, {{.sum_id = 1, .value = 1}});
  const auto bytes = *rec.serialize();

  for (std::size_t n = 0; n < bytes.size(); ++n) {
    const auto cut = FlightRecorder::deserialize(std::span(bytes).first(n));
    CHECK_FALSE(cut.has_value());
  }
  auto bad_magic = bytes;
  bad_magic[0] ^= 0xFF;
  CHECK(FlightRecorder::deserialize(bad_magic).error() == Errc::BadMagic);
  auto bad_version = bytes;
  bad_version[4] = 99;
  CHECK(FlightRecorder::deserialize(bad_version).error() == Errc::BadVersion);
  auto huge_count = bytes;
  huge_count[16] = huge_count[17] = huge_count[18] = huge_count[19] = 0xFF;
  CHECK_FALSE(FlightRecorder::deserialize(huge_count).has_value());
  auto trailing = bytes;
  trailing.push_back(0);
  trailing.push_back(0);
  CHECK_FALSE(FlightRecorder::deserialize(trailing).has_value());
}

TEST_CASE("text dump names the diverging lane and hashes command data", "[sync][recorder]") {
  FlightRecorder rec(7, 0);
  auto b = bundle(4);
  b.cmds.push_back(cmd(1, 3, {9, 9}));
  rec.record_tick(b);
  rec.record_sums(4, {{.sum_id = kLaneVehicles, .value = 42}});
  rec.note_desync(4, kLaneVehicles);
  const std::string text = rec.format_text();
  CHECK(text.find("DESYNC at tick 4") != std::string::npos);
  CHECK(text.find("vehicles") != std::string::npos);
  CHECK(text.find("cmd company=1 client=1 seq=3 kind=1 len=2") != std::string::npos);
  CHECK(text.find("sum 4(vehicles)=000000000000002a") != std::string::npos);
}

TEST_CASE("fnv1a64 known values", "[sync][recorder]") {
  CHECK(fnv1a64({}) == 14695981039346656037ULL);
  const std::uint8_t a[] = {'a'};
  CHECK(fnv1a64(a) == 0xAF63DC4C8601EC8CULL);
}

namespace {

std::string read_data_file(const std::string& name) {
  std::ifstream in(std::string(MF3_TEST_DATA_DIR) + "/" + name, std::ios::binary);
  REQUIRE(in.good());
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

// The files are read by tools/mf3_logdiff (tests/tools/test_logdiff.py). A change here
// means the log format changed: see tests/sync/golden_record.hpp.
TEST_CASE("log formats match the golden files used by tools/mf3_logdiff", "[sync][recorder]") {
  const FlightRecorder rec = golden::make_recorder();
  const auto bytes = rec.serialize();
  REQUIRE(bytes.has_value());
  const std::string expected = read_data_file("golden_v1.mf3l");
  CHECK(std::string(bytes->begin(), bytes->end()) == expected);
  CHECK(rec.format_text() == read_data_file("golden_v1.txt"));
}
