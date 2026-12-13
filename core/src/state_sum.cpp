#include "mf3/core/sync/state_sum.hpp"

#include <algorithm>
#include <utility>

namespace mf3::core {
namespace {

using Sums = std::vector<SumEntry>;

Result<Sums> normalize(const StateSum& in) {
  Sums out = in.sums;
  std::ranges::sort(out, {}, &SumEntry::sum_id);
  const auto dup = std::ranges::adjacent_find(
      out, [](const SumEntry& a, const SumEntry& b) { return a.sum_id == b.sum_id; });
  if (dup != out.end()) {
    return fail(Errc::DuplicateSum);
  }
  return out;
}

const SumEntry* find_lane(const Sums& v, std::uint16_t id) {
  const auto it = std::ranges::find(v, id, &SumEntry::sum_id);
  return it == v.end() ? nullptr : &*it;
}

// Both inputs sorted by sum_id with unique ids.
std::optional<std::uint16_t> first_mismatch(const Sums& a, const Sums& b) {
  // The clock lane decides whether the world lanes can be compared (kSumClockLane).
  const SumEntry* const clock_a = find_lane(a, kSumClockLane);
  const SumEntry* const clock_b = find_lane(b, kSumClockLane);
  const bool clocks_differ = clock_a != nullptr && clock_b != nullptr &&
                             clock_a->value != kSumUnsampled && clock_b->value != kSumUnsampled &&
                             clock_a->value != clock_b->value;
  std::size_t i = 0;
  std::size_t j = 0;
  while (i < a.size() && j < b.size()) {
    if (a[i].sum_id == b[j].sum_id) {
      const bool unsampled = a[i].value == kSumUnsampled || b[j].value == kSumUnsampled;
      const bool gated = clocks_differ && is_clock_gated_lane(a[i].sum_id);
      if (!unsampled && !gated && a[i].sum_id != kSumClockLane && a[i].value != b[j].value) {
        return a[i].sum_id;
      }
      ++i;
      ++j;
    } else {
      const std::uint16_t lone = std::min(a[i].sum_id, b[j].sum_id);
      if (lone != kSumClockLane) {
        return lone;
      }
      // A clock lane on one side only: the other peer does not report it.
      (a[i].sum_id == lone ? i : j) += 1;
    }
  }
  while (i < a.size() && a[i].sum_id == kSumClockLane) ++i;
  while (j < b.size() && b[j].sum_id == kSumClockLane) ++j;
  if (i < a.size()) {
    return a[i].sum_id;
  }
  if (j < b.size()) {
    return b[j].sum_id;
  }
  return std::nullopt;
}

}  // namespace

Result<std::vector<DesyncFinding>> DesyncDetector::record_host(const StateSum& sums) {
  if (sums.world_session_nonce != nonce_) {
    return fail(Errc::WrongNonce);
  }
  auto norm = normalize(sums);
  if (!norm) {
    return fail(norm.error());
  }
  newest_ = std::max(newest_, sums.tick);

  std::vector<DesyncFinding> findings;
  const auto lo = waiting_clients_.lower_bound({sums.tick, 0});
  auto it = lo;
  while (it != waiting_clients_.end() && it->first.first == sums.tick) {
    if (const auto bad = first_mismatch(*norm, it->second)) {
      findings.push_back({it->first.second, sums.tick, *bad});
    }
    it = waiting_clients_.erase(it);
  }
  host_[sums.tick] = std::move(*norm);
  prune();
  return findings;
}

Result<std::vector<DesyncFinding>> DesyncDetector::record_client(ClientId client,
                                                                 const StateSum& sums) {
  if (sums.world_session_nonce != nonce_) {
    return fail(Errc::WrongNonce);
  }
  auto norm = normalize(sums);
  if (!norm) {
    return fail(norm.error());
  }
  newest_ = std::max(newest_, sums.tick);

  std::vector<DesyncFinding> findings;
  if (const auto h = host_.find(sums.tick); h != host_.end()) {
    if (const auto bad = first_mismatch(h->second, *norm)) {
      findings.push_back({client, sums.tick, *bad});
    }
  } else {
    waiting_clients_[{sums.tick, client}] = std::move(*norm);
  }
  prune();
  return findings;
}

void DesyncDetector::reset(WorldNonce nonce) {
  nonce_ = nonce;
  newest_ = 0;
  host_.clear();
  waiting_clients_.clear();
}

void DesyncDetector::prune() {
  if (newest_ < window_) {
    return;
  }
  const Tick oldest_kept = newest_ - window_;
  host_.erase(host_.begin(), host_.lower_bound(oldest_kept));
  waiting_clients_.erase(waiting_clients_.begin(), waiting_clients_.lower_bound({oldest_kept, 0}));
}

}  // namespace mf3::core
