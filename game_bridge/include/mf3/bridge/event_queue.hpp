#pragma once

// What the hooks on the game threads hand over to the writer thread: a small
// fixed record per event. The hooks do nothing else (no counting, no formatting,
// no I/O, no allocation); the writer drains the queue and does the rest.
//
// A bounded ring behind one mutex whose critical section is a copy of 32 bytes.
// A full queue drops the event and counts it; it never waits.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>

namespace mf3::bridge {

enum class EventKind : std::uint8_t {
  ScriptRun,       // value = script entity, a = address of its resource name
  Update,          // GameScriptSystem::Update
  LuaState,        // a = wrapper, b = Lua state
  ReseedCallback,  // value = seed, extra = update counter (low 32 bits), a = script reference
  GameTimeEntity,  // value = entity of the world's GameTime component (learned from the game)
  GameTimeSample,  // value = 1 if readable, extra = Update call number (low 32 bits),
                   // a = tickCount, b = updateCount (0 when not readable)
  ReseedNonce,     // a = new world nonce of the reseeding
  // The GameTime probe (probe_gametime=1): `a` = tickCount | updateCount << 32 as read,
  // `extra` = low 32 bits of the performance counter in microseconds.
  GameTimeCall,    // in GameTimeChanged: value bit 0 = readable, bit 1 = engine of the CGameTime
                   // is the one of the Update hook, b = that engine, c = the CGameTime
  GameTimeUpdate,  // in GameScriptSystem::Update: value = 1 if readable, b = Update call number
};

struct LogEvent {
  EventKind kind = EventKind::ScriptRun;
  std::uint32_t thread = 0;
  std::uint32_t value = 0;
  std::uint32_t extra = 0;
  std::uint64_t a = 0;
  std::uint64_t b = 0;
  std::uint64_t c = 0;  // GameTimeCall: the CGameTime (rcx)
};

class EventQueue {
 public:
  static constexpr std::size_t kCapacity = 8192;

  struct Push {
    bool queued = false;
    bool wake = false;  // at least half full: the writer should not wait for its timer
  };

  Push push(const LogEvent& event) noexcept {
    const std::lock_guard lock(mutex_);
    if (size_ == kCapacity) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return {.queued = false, .wake = true};
    }
    ring_[(head_ + size_) % kCapacity] = event;
    ++size_;
    return {.queued = true, .wake = size_ >= kCapacity / 2};
  }

  // Moves up to out.size() events, oldest first, into `out`; returns how many.
  std::size_t drain(std::span<LogEvent> out) noexcept {
    const std::lock_guard lock(mutex_);
    std::size_t count = 0;
    while (count < out.size() && size_ != 0) {
      out[count++] = ring_[head_];
      head_ = (head_ + 1) % kCapacity;
      --size_;
    }
    return count;
  }

  [[nodiscard]] std::uint64_t dropped() const noexcept {
    return dropped_.load(std::memory_order_relaxed);
  }

 private:
  std::mutex mutex_;
  std::array<LogEvent, kCapacity> ring_{};
  std::size_t head_ = 0;
  std::size_t size_ = 0;
  std::atomic<std::uint64_t> dropped_{0};
};

}  // namespace mf3::bridge
