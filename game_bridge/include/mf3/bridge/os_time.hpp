#pragma once

// Portable pieces of the deterministic `os.*` of the Lua scripts: the time the
// scripts see is a function of the simulation counter (GameTime.updateCount) and
// nothing else, the calendar is UTC, and the zone names of strftime are pinned.
// The hooks that put these values into the game are in os_hooks.hpp (Windows).

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace mf3::bridge {

// The time of the world at update 0: 2024-01-01T00:00:00Z. Fixed, so that a value
// a script keeps in a save means the same thing after a load.
constexpr std::int64_t kGameEpochUnix = 1704067200;
// Milliseconds the scripts see per update. A unit, not a measurement: the real
// duration of an update depends on the game speed.
constexpr std::int64_t kGameMsPerUpdate = 50;

// Milliseconds of game time at `updates`.
[[nodiscard]] std::int64_t game_time_ms(std::uint64_t updates) noexcept;

// What `os.time()` (and `os.date()` without a time) is at `updates`: the epoch plus
// the whole seconds of game time.
[[nodiscard]] std::int64_t game_unix_time(std::uint64_t updates) noexcept;

// What the CRT `clock()` returns at `updates` (milliseconds, CLOCKS_PER_SEC is 1000
// there). A 32 bit `long` like the CRT's, so it wraps the same way (never negative).
[[nodiscard]] std::int32_t game_clock_ticks(std::uint64_t updates) noexcept;

// The fields of the CRT's `struct tm` in this order (nine `int`s), which is what the
// hooks read and write in the game's memory.
struct CivilTime {
  std::int32_t sec = 0;    // 0..60
  std::int32_t min = 0;    // 0..59
  std::int32_t hour = 0;   // 0..23
  std::int32_t mday = 1;   // 1..31
  std::int32_t mon = 0;    // 0..11
  std::int32_t year = 70;  // years since 1900
  std::int32_t wday = 0;   // 0 = Sunday
  std::int32_t yday = 0;   // 0..365
  std::int32_t isdst = 0;  // always 0: UTC has no daylight saving

  friend bool operator==(const CivilTime&, const CivilTime&) = default;
};
static_assert(sizeof(CivilTime) == 36);

// Last second `_mktime64` accepts: 3000-12-31T23:59:59Z. Earlier than 1970 is refused
// as well.
constexpr std::int64_t kMaxCivilUnix = 32535215999;

// The calendar time of `unix_time` in UTC (the CRT's `_gmtime64`). A time outside
// 0..kMaxCivilUnix is still converted correctly (the proleptic Gregorian calendar).
[[nodiscard]] CivilTime civil_from_unix(std::int64_t unix_time) noexcept;

// `_mktime64` read as UTC: the fields may be out of range (month 14, day 0, second
// 90 ...) and are normalized in place, `wday` and `yday` are filled in and `isdst`
// is set to 0. Returns the time, or -1 and leaves `time` alone when the result is
// not in 0..kMaxCivilUnix. `isdst` on input is ignored.
[[nodiscard]] std::int64_t unix_from_civil(CivilTime& time) noexcept;

// What a format becomes with the zone pinned to UTC: `%Z` (the zone name, which is
// the name of the computer's zone) becomes "UTC" and `%z` becomes "+0000"; `%%` stays
// as it is. The rest of the format is copied unchanged. Writes the result and a
// terminating zero to `out` and returns its length; nothing when it does not fit.
[[nodiscard]] std::optional<std::size_t> pin_zone_in_format(std::string_view format,
                                                            std::span<char> out) noexcept;

// True when the format has a `%Z` or `%z` conversion.
[[nodiscard]] bool format_has_zone(std::string_view format) noexcept;

}  // namespace mf3::bridge
