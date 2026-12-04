#include "mf3/bridge/probe_report.hpp"

#include <algorithm>
#include <cstdio>

namespace mf3::bridge {
namespace {

constexpr std::size_t kLineSize = 640;

// Appends the `size` characters that snprintf wrote (a failed or truncated call is cut).
void append_written(std::string& out, const std::array<char, kLineSize>& line, int size) {
  if (size <= 0) return;
  out.append(line.data(), std::min<std::size_t>(static_cast<std::size_t>(size), kLineSize - 1));
}

unsigned long long u64(std::uint64_t value) noexcept {
  return static_cast<unsigned long long>(value);
}

long long i64(std::int64_t value) noexcept { return static_cast<long long>(value); }

}  // namespace

// ---------------------------------------------------------------- allocator probe

AllocVerdict classify_alloc_case(const AllocProbeCase& value) noexcept {
  // Only a text that does not fit inside the string can say where the game allocates.
  if (value.expected_size <= kProbeSsoCapacity) return AllocVerdict::Inconclusive;
  if (!value.content_ok || value.size != value.expected_size || value.capacity < value.size) {
    return AllocVerdict::Inconclusive;
  }
  if (value.capacity <= kProbeSsoCapacity || value.data == 0) return AllocVerdict::Inconclusive;

  const std::uint64_t bytes = value.capacity + 1;  // what the STL asks the allocator for
  if (bytes < kProbeBigAllocation) {
    return value.heap_size_data >= 0 && static_cast<std::uint64_t>(value.heap_size_data) >= bytes
               ? AllocVerdict::ProcessHeap
               : AllocVerdict::NotProcessHeap;
  }
  // From 4096 bytes the STL over-aligns by hand: the block starts 8 to 39 bytes before the
  // 32 byte aligned data, and its pointer is stored in the 8 bytes right before the data.
  if (value.stored_block == 0 || value.stored_block >= value.data ||
      value.data % kProbeBigAlignment != 0) {
    return AllocVerdict::LayoutDiffers;
  }
  const std::uint64_t back = value.data - value.stored_block;
  if (back < sizeof(void*) || back > kProbeBigPadding) return AllocVerdict::LayoutDiffers;
  return value.heap_size_block >= 0 &&
                 static_cast<std::uint64_t>(value.heap_size_block) >= bytes + back
             ? AllocVerdict::ProcessHeap
             : AllocVerdict::NotProcessHeap;
}

AllocVerdict combine_alloc_verdicts(std::span<const AllocVerdict> verdicts) noexcept {
  if (verdicts.empty()) return AllocVerdict::Inconclusive;
  bool all_process = true;
  bool any_inconclusive = false;
  for (const AllocVerdict verdict : verdicts) {
    if (verdict == AllocVerdict::NotProcessHeap) return AllocVerdict::NotProcessHeap;
    if (verdict == AllocVerdict::LayoutDiffers) return AllocVerdict::LayoutDiffers;
    if (verdict == AllocVerdict::Inconclusive) any_inconclusive = true;
    if (verdict != AllocVerdict::ProcessHeap) all_process = false;
  }
  if (any_inconclusive || !all_process) return AllocVerdict::Inconclusive;
  return AllocVerdict::ProcessHeap;
}

std::string_view alloc_verdict_text(AllocVerdict verdict) noexcept {
  switch (verdict) {
    case AllocVerdict::Inconclusive:
      return "inconclusive";
    case AllocVerdict::ProcessHeap:
      return "process_heap";
    case AllocVerdict::NotProcessHeap:
      return "NOT_process_heap";
    case AllocVerdict::LayoutDiffers:
      return "layout_differs";
  }
  return "inconclusive";
}

std::string_view alloc_verdict_advice(AllocVerdict verdict) noexcept {
  switch (verdict) {
    case AllocVerdict::Inconclusive:
      return "the probe did not see the game's strings: see the case lines, repeat or use the "
             "chunked reply (15 characters at most)";
    case AllocVerdict::ProcessHeap:
      return "the game's long strings are blocks of the process heap, so HeapAlloc replies fit "
             "(together with a run of the Lua side without a crash)";
    case AllocVerdict::NotProcessHeap:
      return "do NOT reply with HeapAlloc: use the MidHook on the CRT getenv call inside the "
             "wrapper, or replies of 15 characters at most";
    case AllocVerdict::LayoutDiffers:
      return "a big string is not laid out like the STL's over-aligned block: do not reply "
             "with strings of 4096 bytes or more; the shorter ones may be fine";
  }
  return "";
}

std::string format_alloc_case(const AllocProbeCase& value, AllocVerdict verdict) {
  std::array<char, kLineSize> line{};
  const std::string name(value.name);
  std::string out;
  append_written(
      out, line,
      std::snprintf(line.data(), line.size(),
                    "alloc probe case=%s len=%llu size=%llu cap=%llu content=%d "
                    "data=0x%llx block=0x%llx heapsize_data=%lld heapsize_block=%lld "
                    "verdict=%.*s",
                    name.c_str(), u64(value.expected_size), u64(value.size), u64(value.capacity),
                    value.content_ok ? 1 : 0, u64(value.data), u64(value.stored_block),
                    i64(value.heap_size_data), i64(value.heap_size_block),
                    static_cast<int>(alloc_verdict_text(verdict).size()),
                    alloc_verdict_text(verdict).data()));
  return out;
}

// ---------------------------------------------------------------- GameTime probe

void GameTimeProbe::bin(Bins& bins, std::int64_t difference) noexcept {
  std::size_t index = 0;
  if (difference <= -2) {
    index = 0;
  } else if (difference == -1) {
    index = 1;
  } else if (difference == 0) {
    index = 2;
  } else if (difference == 1) {
    index = 3;
  } else {
    index = 4;
  }
  ++bins[index];
}

void GameTimeProbe::note(Stream& stream, const GameTimeProbeSample& sample) {
  ++stream.calls;
  bool found = false;
  for (std::size_t i = 0; i < stream.thread_count; ++i) {
    if (stream.threads[i].id == sample.thread) {
      ++stream.threads[i].count;
      found = true;
      break;
    }
  }
  if (!found) {
    if (stream.thread_count < kMaxThreads) {
      stream.threads[stream.thread_count++] = {.id = sample.thread, .count = 1};
    } else {
      ++stream.other_threads;
    }
  }

  if (stream.has_time) {
    // Unsigned 32 bit subtraction: right across the wrap of the clock (after about 71 min).
    const std::uint64_t gap = static_cast<std::uint32_t>(sample.time_us - stream.last_time_us);
    stream.span_us += gap;
    stream.gap_sum_us += gap;
    stream.last_gap_us = gap;
    if (stream.gaps == 0 || gap < stream.gap_min_us) stream.gap_min_us = gap;
    stream.gap_max_us = std::max(stream.gap_max_us, gap);
    ++stream.gaps;
  }
  stream.has_time = true;
  stream.last_time_us = sample.time_us;

  if (!sample.readable) {
    ++stream.unreadable;
    return;
  }
  if (stream.has_counter) {
    const std::int64_t updates = std::int64_t{sample.updates} - stream.last_updates;
    const std::int64_t ticks = std::int64_t{sample.ticks} - stream.last_ticks;
    if (updates < 0) {
      ++stream.updates_back;
    } else if (updates == 0) {
      ++stream.updates_same;
    } else if (updates == 1) {
      ++stream.updates_step1;
    } else {
      ++stream.updates_more;
    }
    if (ticks < 0) {
      ++stream.ticks_back;
    } else if (ticks == 0) {
      ++stream.ticks_same;
    } else if (ticks == 1) {
      ++stream.ticks_step1;
    } else {
      ++stream.ticks_more;
    }
    if (ticks > 0 && updates == 0) ++stream.paused_ticks;
  }
  stream.has_counter = true;
  stream.last_ticks = sample.ticks;
  stream.last_updates = sample.updates;
}

GameTimeProbe::Object* GameTimeProbe::object_for(std::uint64_t id) {
  for (std::size_t i = 0; i < object_count_; ++i) {
    if (objects_[i].id == id) return &objects_[i];
  }
  if (object_count_ == kMaxObjects) return nullptr;
  objects_[object_count_].id = id;
  return &objects_[object_count_++];
}

std::string GameTimeProbe::on_hook(const GameTimeProbeSample& sample) {
  std::string out;
  std::array<char, kLineSize> line{};
  ++hook_calls_;
  Object* object = object_for(sample.object);
  if (object == nullptr) {
    ++other_object_calls_;
  } else {
    // The engine is compared with the one the same object showed before: with two objects
    // taking turns, a comparison with the previous call of any object would change at every
    // call.
    if (object->has_engine && sample.engine != object->last_engine) {
      ++object->engine_changes;
      append_written(out, line,
                     std::snprintf(line.data(), line.size(),
                                   "gametime probe: engine read in GameTimeChanged changed "
                                   "0x%llx -> 0x%llx (object 0x%llx, hook call %llu; a world was "
                                   "loaded)\n",
                                   u64(object->last_engine), u64(sample.engine), u64(object->id),
                                   u64(hook_calls_)));
    }
    object->has_engine = true;
    object->last_engine = sample.engine;
    if (sample.engine_is_update_engine) {
      ++object->engine_equal;
    } else {
      ++object->engine_differs;
    }
  }

  std::array<char, 24> against{};
  if (sample.readable && has_update_) {
    const std::int64_t difference = std::int64_t{sample.updates} - last_update_updates_;
    bin(hook_minus_prev_update_, difference);
    if (object != nullptr) bin(object->minus_prev_update, difference);
    static_cast<void>(std::snprintf(against.data(), against.size(), "%+lld", i64(difference)));
  } else {
    static_cast<void>(std::snprintf(against.data(), against.size(), "?"));
  }
  if (sample.readable) {
    has_pending_hook_ = true;
    pending_hook_updates_ = sample.updates;
    if (object != nullptr) {
      object->has_pending = true;
      object->pending_updates = sample.updates;
    }
  }
  note(hook_, sample);
  if (object != nullptr) note(object->stream, sample);

  if (hook_calls_ <= kDetailHooks) {
    append_written(out, line,
                   std::snprintf(line.data(), line.size(),
                                 "gametime hook n=%llu tid=%u object=0x%llx gap_us=%llu "
                                 "readable=%d ticks=%d updates=%d vs_last_update=%s "
                                 "engine_same_as_update=%d\n",
                                 u64(hook_calls_), sample.thread, u64(sample.object),
                                 u64(hook_.last_gap_us), sample.readable ? 1 : 0, sample.ticks,
                                 sample.updates, against.data(),
                                 sample.engine_is_update_engine ? 1 : 0));
  }
  return out;
}

std::string GameTimeProbe::on_update(const GameTimeProbeSample& sample) {
  std::string out;
  std::array<char, kLineSize> line{};
  ++update_calls_;
  note(update_, sample);
  if (sample.readable) {
    if (has_pending_hook_) {
      bin(hook_minus_next_update_, std::int64_t{pending_hook_updates_} - sample.updates);
      has_pending_hook_ = false;
    }
    for (std::size_t i = 0; i < object_count_; ++i) {
      Object& object = objects_[i];
      if (object.has_pending) {
        bin(object.minus_next_update, std::int64_t{object.pending_updates} - sample.updates);
        object.has_pending = false;
      }
    }
    has_update_ = true;
    last_update_updates_ = sample.updates;
  }
  if (update_calls_ <= kDetailUpdates) {
    append_written(out, line,
                   std::snprintf(line.data(), line.size(),
                                 "gametime update n=%llu tid=%u gap_us=%llu readable=%d "
                                 "ticks=%d updates=%d\n",
                                 u64(sample.update_calls), sample.thread, u64(update_.last_gap_us),
                                 sample.readable ? 1 : 0, sample.ticks, sample.updates));
  }
  return out;
}

namespace {

void append_threads(std::string& out, std::span<const std::uint32_t> ids,
                    std::span<const std::uint64_t> counts) {
  std::array<char, 48> item{};
  for (std::size_t i = 0; i < ids.size(); ++i) {
    const int size = std::snprintf(item.data(), item.size(), "%s%u:%llu", i == 0 ? "" : ",", ids[i],
                                   u64(counts[i]));
    if (size > 0) out.append(item.data(), static_cast<std::size_t>(size));
  }
}

}  // namespace

std::string GameTimeProbe::summary() const {
  std::string out;
  std::array<char, kLineSize> line{};
  const auto stream_lines = [&](const char* name, const Stream& stream) {
    std::string threads;
    std::array<std::uint32_t, kMaxThreads> ids{};
    std::array<std::uint64_t, kMaxThreads> counts{};
    for (std::size_t i = 0; i < stream.thread_count; ++i) {
      ids[i] = stream.threads[i].id;
      counts[i] = stream.threads[i].count;
    }
    append_threads(threads, std::span(ids).first(stream.thread_count),
                   std::span(counts).first(stream.thread_count));
    const std::uint64_t rate_x100 =
        stream.span_us == 0 ? 0 : stream.calls * 100'000'000ULL / stream.span_us;
    const std::uint64_t gap_avg = stream.gaps == 0 ? 0 : stream.gap_sum_us / stream.gaps;
    append_written(
        out, line,
        std::snprintf(line.data(), line.size(),
                      "gametime probe %s: calls=%llu unreadable=%llu span_ms=%llu "
                      "rate_per_s=%llu.%02llu gap_us_min/avg/max=%llu/%llu/%llu "
                      "threads(tid:calls)=%s other_threads=%llu\n",
                      name, u64(stream.calls), u64(stream.unreadable), u64(stream.span_us / 1000),
                      u64(rate_x100 / 100), u64(rate_x100 % 100), u64(stream.gap_min_us),
                      u64(gap_avg), u64(stream.gap_max_us), threads.c_str(),
                      u64(stream.other_threads)));
    append_written(
        out, line,
        std::snprintf(line.data(), line.size(),
                      "gametime probe %s counters: updateCount back/same/+1/more=%llu/%llu/%llu/"
                      "%llu tickCount back/same/+1/more=%llu/%llu/%llu/%llu ticks_grew_while_"
                      "updates_stood=%llu\n",
                      name, u64(stream.updates_back), u64(stream.updates_same),
                      u64(stream.updates_step1), u64(stream.updates_more), u64(stream.ticks_back),
                      u64(stream.ticks_same), u64(stream.ticks_step1), u64(stream.ticks_more),
                      u64(stream.paused_ticks)));
  };
  stream_lines("GameTimeChanged", hook_);
  stream_lines("Update", update_);
  append_written(
      out, line,
      std::snprintf(line.data(), line.size(),
                    "gametime probe hook minus last Update (updateCount) <=-2/-1/0/+1/>=+2: "
                    "%llu/%llu/%llu/%llu/%llu\n",
                    u64(hook_minus_prev_update_[0]), u64(hook_minus_prev_update_[1]),
                    u64(hook_minus_prev_update_[2]), u64(hook_minus_prev_update_[3]),
                    u64(hook_minus_prev_update_[4])));
  append_written(
      out, line,
      std::snprintf(line.data(), line.size(),
                    "gametime probe last hook before an Update minus that Update (updateCount) "
                    "<=-2/-1/0/+1/>=+2: %llu/%llu/%llu/%llu/%llu\n",
                    u64(hook_minus_next_update_[0]), u64(hook_minus_next_update_[1]),
                    u64(hook_minus_next_update_[2]), u64(hook_minus_next_update_[3]),
                    u64(hook_minus_next_update_[4])));
  std::uint64_t engine_changes = 0;
  for (std::size_t i = 0; i < object_count_; ++i) engine_changes += objects_[i].engine_changes;
  append_written(out, line,
                 std::snprintf(line.data(), line.size(),
                               "gametime probe hook objects=%llu (CGameTime pointers told apart; "
                               "calls of further ones=%llu) engine changes (per object)=%llu\n",
                               u64(object_count_), u64(other_object_calls_),
                               u64(engine_changes)));
  for (std::size_t i = 0; i < object_count_; ++i) {
    const Object& object = objects_[i];
    std::array<char, 48> name{};
    static_cast<void>(std::snprintf(name.data(), name.size(), "object#%zu(0x%llx)", i + 1,
                                    u64(object.id)));
    stream_lines(name.data(), object.stream);
    append_written(
        out, line,
        std::snprintf(line.data(), line.size(),
                      "gametime probe %s hook minus last Update <=-2/-1/0/+1/>=+2: "
                      "%llu/%llu/%llu/%llu/%llu; last call before an Update minus that Update: "
                      "%llu/%llu/%llu/%llu/%llu; engine equals the Update's: %llu of %llu calls; "
                      "engine changes=%llu\n",
                      name.data(), u64(object.minus_prev_update[0]),
                      u64(object.minus_prev_update[1]), u64(object.minus_prev_update[2]),
                      u64(object.minus_prev_update[3]), u64(object.minus_prev_update[4]),
                      u64(object.minus_next_update[0]), u64(object.minus_next_update[1]),
                      u64(object.minus_next_update[2]), u64(object.minus_next_update[3]),
                      u64(object.minus_next_update[4]), u64(object.engine_equal),
                      u64(object.engine_equal + object.engine_differs),
                      u64(object.engine_changes)));
  }
  return out;
}

std::string GameTimeProbe::take_summary() {
  if (hook_calls_ == summarized_hook_calls_ && update_calls_ == summarized_update_calls_) {
    return {};
  }
  summarized_hook_calls_ = hook_calls_;
  summarized_update_calls_ = update_calls_;
  return summary();
}

}  // namespace mf3::bridge
