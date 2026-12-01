#pragma once

// Fixed recording behind tests/tools/data/golden_v1.mf3l and golden_v1.txt. The Python tool
// tools/mf3_logdiff reads both files (tests/tools/test_logdiff.py), and test_flight_recorder.cpp
// checks that serialize() / format_text() still produce them byte for byte. When the format
// changes on purpose: bump the version in flight_recorder.cpp, regenerate the files, update
// tools/mf3_logdiff and docs/LOGDIFF.md.

#include <cstdint>

#include "mf3/sync/flight_recorder.hpp"
#include "mf3/sync/ports.hpp"

namespace mf3::sync::golden {

inline FlightRecorder make_recorder() {
  using namespace mf3::core;
  FlightRecorder rec(7, 0);
  const auto bundle = [](Tick t, bool paused, std::uint8_t speed) {
    TickBundle b;
    b.world_session_nonce = 7;
    b.target_tick = t;
    b.granted_tick = t;
    b.paused = paused;
    b.sim_speed = speed;
    return b;
  };
  auto t0 = bundle(0, false, 1);
  t0.cmds.push_back(BundleCmd{.acting_company_id = 1,
                              .client_id = 0,
                              .client_seq = 1,
                              .cmd_kind = CmdKind::ApiCmd,
                              .cmd_data = {1, 2, 3}});
  Bytes pattern(40);
  for (std::size_t i = 0; i < pattern.size(); ++i) {
    pattern[i] = static_cast<std::uint8_t>(i * 7U + 3U);
  }
  t0.cmds.push_back(BundleCmd{.acting_company_id = 2,
                              .client_id = 2,
                              .client_seq = 9,
                              .cmd_kind = CmdKind::NativeCmd,
                              .cmd_data = pattern});
  rec.record_tick(t0);
  rec.record_tick(bundle(1, true, 2));
  rec.record_tick(bundle(2, false, 4));
  rec.record_tick(bundle(3, false, 1));
  auto t4 = bundle(4, false, 1);
  t4.cmds.push_back(BundleCmd{.acting_company_id = 1,
                              .client_id = 0,
                              .client_seq = 2,
                              .cmd_kind = CmdKind::ApiCmd,
                              .cmd_data = {}});
  rec.record_tick(t4);
  rec.record_sums(2, {{.sum_id = kLaneFinance, .value = 100},
                      {.sum_id = kLaneSimTick, .value = 2},
                      {.sum_id = kLaneExecDigest, .value = 0xDEADBEEFCAFEULL}});
  rec.record_sums(4, {{.sum_id = kLaneFinance, .value = 250},
                      {.sum_id = kLaneSimTick, .value = 4},
                      {.sum_id = kLaneExecDigest, .value = 0x0123456789ABCDEFULL}});
  rec.note_desync(4, kLaneFinance);
  return rec;
}

}  // namespace mf3::sync::golden
