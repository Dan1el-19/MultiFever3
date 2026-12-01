#include "mf3/sync/flight_recorder.hpp"

#include <format>
#include <ranges>

#include "mf3/core/net/byte_io.hpp"
#include "mf3/sync/ports.hpp"

namespace mf3::sync {

using mf3::core::ByteReader;
using mf3::core::Bytes;
using mf3::core::ByteWriter;
using mf3::core::Errc;
using mf3::core::fail;
using mf3::core::Result;

namespace {
constexpr std::uint32_t kMagic = 0x4C46334DU;  // "M3FL" in little-endian bytes
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kMaxRecordBundle = std::size_t{2} << 20U;
constexpr std::uint32_t kMaxRecords = 50'000'000;
constexpr std::size_t kMaxSums = 1024;
}  // namespace

std::uint64_t fnv1a64(std::span<const std::uint8_t> data, std::uint64_t seed) noexcept {
  std::uint64_t h = seed;
  for (const std::uint8_t b : data) {
    h ^= b;
    h *= 1099511628211ULL;
  }
  return h;
}

void FlightRecorder::record_tick(const mf3::core::TickBundle& bundle) {
  if (capacity_ != 0 && records_.size() >= capacity_) {
    records_.pop_front();
  }
  records_.push_back(TickRecord{.bundle = bundle, .sums = {}});
}

bool FlightRecorder::record_sums(mf3::core::Tick tick, std::vector<mf3::core::SumEntry> sums) {
  for (TickRecord& rec : std::views::reverse(records_)) {
    if (rec.bundle.target_tick == tick) {
      rec.sums = std::move(sums);
      return true;
    }
  }
  return false;
}

Result<Bytes> FlightRecorder::serialize() const {
  Bytes out;
  ByteWriter w(out);
  w.u32(kMagic);
  w.u32(kVersion);
  w.u64(nonce_);
  w.u32(static_cast<std::uint32_t>(records_.size()));
  for (const TickRecord& rec : records_) {
    Bytes bundle;
    ByteWriter bw(bundle);
    rec.bundle.encode(bw);
    if (!bw.ok() || bundle.size() > kMaxRecordBundle || rec.sums.size() > kMaxSums) {
      return fail(Errc::TooLarge);
    }
    w.blob(bundle);
    w.u32(static_cast<std::uint32_t>(rec.sums.size()));
    for (const auto& s : rec.sums) {
      w.u16(s.sum_id);
      w.u64(s.value);
    }
  }
  w.u8(desync_ ? 1 : 0);
  if (desync_) {
    w.u64(desync_->tick);
    w.u16(desync_->sum_id);
  }
  if (!w.ok()) {
    return fail(Errc::TooLarge);
  }
  return out;
}

Result<FlightRecorder> FlightRecorder::deserialize(std::span<const std::uint8_t> bytes) {
  ByteReader r(bytes);
  if (r.u32() != kMagic) {
    return fail(Errc::BadMagic);
  }
  if (r.u32() != kVersion) {
    return fail(Errc::BadVersion);
  }
  FlightRecorder rec(r.u64(), 0);
  // Smallest record: blob length (4) + minimal bundle (30) + sum count (4).
  const std::uint32_t n = r.count(38, kMaxRecords);
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    const auto blob = r.blob(kMaxRecordBundle);
    if (!r.ok()) {
      break;
    }
    auto bundle = mf3::core::TickBundle::decode(blob);
    if (!bundle) {
      return fail(bundle.error());
    }
    TickRecord tr{.bundle = std::move(*bundle), .sums = {}};
    const std::uint32_t sums = r.count(10, kMaxSums);
    for (std::uint32_t k = 0; k < sums && r.ok(); ++k) {
      mf3::core::SumEntry e;
      e.sum_id = r.u16();
      e.value = r.u64();
      tr.sums.push_back(e);
    }
    rec.records_.push_back(std::move(tr));
  }
  if (r.u8() == 1) {
    DesyncNote note;
    note.tick = r.u64();
    note.sum_id = r.u16();
    rec.desync_ = note;
  }
  if (const auto done = r.finish(); !done) {
    return fail(done.error());
  }
  return rec;
}

std::string FlightRecorder::format_text() const {
  std::string out = std::format("mf3 flight record: nonce={} ticks={}\n", nonce_, records_.size());
  if (desync_) {
    out += std::format("DESYNC at tick {}, first diverging lane {} ({})\n", desync_->tick,
                       desync_->sum_id, lane_name(desync_->sum_id));
  }
  for (const TickRecord& rec : records_) {
    const auto& b = rec.bundle;
    out += std::format("tick {} paused={} speed={} cmds={}\n", b.target_tick, b.paused ? 1 : 0,
                       b.sim_speed, b.cmds.size());
    for (const auto& c : b.cmds) {
      out += std::format("  cmd company={} client={} seq={} kind={} len={} fnv={:016x}\n",
                         c.acting_company_id, c.client_id, c.client_seq,
                         static_cast<unsigned>(c.cmd_kind), c.cmd_data.size(), fnv1a64(c.cmd_data));
    }
    for (const auto& s : rec.sums) {
      out += std::format("  sum {}({})={:016x}\n", s.sum_id, lane_name(s.sum_id), s.value);
    }
  }
  return out;
}

}  // namespace mf3::sync
