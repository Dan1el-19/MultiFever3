#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#include "mf3/bridge/os_time.hpp"
#include "mf3/bridge/symbol_resolver.hpp"
#include "os_image.hpp"

namespace {

using namespace mf3::bridge;
using mf3::core::Errc;
using mf3::test::kOsBase;
using mf3::test::PeBuilder;

// The same calendar from the standard library.
CivilTime reference_civil(std::int64_t unix_time) {
  using namespace std::chrono;
  const sys_seconds point{seconds{unix_time}};
  const sys_days day = floor<days>(point);
  const year_month_day date{day};
  const auto second_of_day = (point - day).count();
  CivilTime time;
  time.sec = static_cast<int>(second_of_day % 60);
  time.min = static_cast<int>(second_of_day / 60 % 60);
  time.hour = static_cast<int>(second_of_day / 3600);
  time.mday = static_cast<int>(static_cast<unsigned>(date.day()));
  time.mon = static_cast<int>(static_cast<unsigned>(date.month())) - 1;
  time.year = static_cast<int>(date.year()) - 1900;
  time.wday = static_cast<int>(weekday{day}.c_encoding());
  time.yday = static_cast<int>((day - sys_days{date.year() / January / 1}).count());
  return time;
}

std::string pinned(std::string_view format) {
  std::array<char, 64> out{};
  const auto size = pin_zone_in_format(format, out);
  REQUIRE(size);
  return std::string(out.data(), *size);
}

}  // namespace

TEST_CASE("the game clock is a function of the update counter", "[os_time]") {
  CHECK(game_time_ms(0) == 0);
  CHECK(game_time_ms(20) == 1000);
  CHECK(game_unix_time(0) == kGameEpochUnix);
  CHECK(game_unix_time(19) == kGameEpochUnix);
  CHECK(game_unix_time(20) == kGameEpochUnix + 1);
  CHECK(game_unix_time(20 * 3600) == kGameEpochUnix + 3600);
  CHECK(game_clock_ticks(0) == 0);
  CHECK(game_clock_ticks(1) == 50);
  CHECK(game_clock_ticks(681) == 34050);
  // Wraps like a 32 bit clock_t and is never negative.
  CHECK(game_clock_ticks((std::uint64_t{1} << 31U) / 50 + 1) >= 0);
  CHECK(game_time_ms(~std::uint64_t{0}) > 0);  // absurd counters do not overflow
  CHECK(game_unix_time(~std::uint64_t{0}) > kGameEpochUnix);
}

TEST_CASE("the epoch is the first of January 2024 UTC", "[os_time]") {
  const CivilTime epoch = civil_from_unix(kGameEpochUnix);
  CHECK(epoch == CivilTime{.sec = 0,
                           .min = 0,
                           .hour = 0,
                           .mday = 1,
                           .mon = 0,
                           .year = 124,
                           .wday = 1,
                           .yday = 0,
                           .isdst = 0});
}

TEST_CASE("known dates", "[os_time]") {
  CHECK(civil_from_unix(0) == CivilTime{.sec = 0,
                                        .min = 0,
                                        .hour = 0,
                                        .mday = 1,
                                        .mon = 0,
                                        .year = 70,
                                        .wday = 4,
                                        .yday = 0,
                                        .isdst = 0});
  // 2024-02-29T12:34:56Z, a leap day, Thursday, day 59 of the year.
  CHECK(civil_from_unix(1709210096) == CivilTime{.sec = 56,
                                                 .min = 34,
                                                 .hour = 12,
                                                 .mday = 29,
                                                 .mon = 1,
                                                 .year = 124,
                                                 .wday = 4,
                                                 .yday = 59,
                                                 .isdst = 0});
  // 1969-12-31T23:59:59Z (before the epoch of the CRT, but a valid calendar).
  CHECK(civil_from_unix(-1) == CivilTime{.sec = 59,
                                         .min = 59,
                                         .hour = 23,
                                         .mday = 31,
                                         .mon = 11,
                                         .year = 69,
                                         .wday = 3,
                                         .yday = 364,
                                         .isdst = 0});
  // 3000-12-31T23:59:59Z, the last second the CRT accepts.
  CHECK(civil_from_unix(kMaxCivilUnix) == CivilTime{.sec = 59,
                                                    .min = 59,
                                                    .hour = 23,
                                                    .mday = 31,
                                                    .mon = 11,
                                                    .year = 1100,
                                                    .wday = 3,
                                                    .yday = 364,
                                                    .isdst = 0});
}

TEST_CASE("the calendar agrees with the standard library", "[os_time]") {
  for (std::int64_t t = -400'000'000; t <= kMaxCivilUnix; t += 86400 * 37 + 12345) {
    INFO("t=" << t);
    CHECK(civil_from_unix(t) == reference_civil(t));
  }
}

TEST_CASE("a calendar time converts back to the same second", "[os_time]") {
  for (std::int64_t t = 0; t <= kMaxCivilUnix; t += 86400 * 41 + 3601) {
    INFO("t=" << t);
    CivilTime time = civil_from_unix(t);
    const CivilTime before = time;
    CHECK(unix_from_civil(time) == t);
    CHECK(time == before);
  }
}

TEST_CASE("fields out of range are normalized like mktime does", "[os_time]") {
  const auto convert = [](CivilTime time) {
    const std::int64_t result = unix_from_civil(time);
    return std::pair{result, time};
  };
  CivilTime base = civil_from_unix(kGameEpochUnix);  // 2024-01-01T00:00:00Z

  CivilTime month14 = base;
  month14.mon = 13;  // February 2025
  month14.mday = 1;
  const auto [t14, c14] = convert(month14);
  CHECK(c14.year == 125);
  CHECK(c14.mon == 1);
  CHECK(c14.mday == 1);
  CHECK(t14 == kGameEpochUnix + (366 + 31) * 86400LL);

  CivilTime day0 = base;
  day0.mday = 0;  // the last day of December 2023
  const auto [t0, c0] = convert(day0);
  CHECK(t0 == kGameEpochUnix - 86400);
  CHECK(c0.year == 123);
  CHECK(c0.mon == 11);
  CHECK(c0.mday == 31);

  CivilTime seconds = base;
  seconds.sec = 3661;  // 1 hour 1 minute 1 second
  const auto [ts, cs] = convert(seconds);
  CHECK(ts == kGameEpochUnix + 3661);
  CHECK(cs.hour == 1);
  CHECK(cs.min == 1);
  CHECK(cs.sec == 1);

  CivilTime negative_month = base;
  negative_month.mon = -1;  // December 2023
  const auto [tn, cn] = convert(negative_month);
  CHECK(cn.year == 123);
  CHECK(cn.mon == 11);
  CHECK(tn == kGameEpochUnix - 31 * 86400LL);
}

TEST_CASE("daylight saving and the weekday of the input are ignored", "[os_time]") {
  CivilTime time = civil_from_unix(kGameEpochUnix + 4 * 86400);
  const CivilTime expected = time;
  time.isdst = 1;
  time.wday = 6;
  time.yday = 200;
  CHECK(unix_from_civil(time) == kGameEpochUnix + 4 * 86400);
  CHECK(time == expected);  // all three are filled in again
}

TEST_CASE("times outside 1970..3000 are refused and the fields stay", "[os_time]") {
  CivilTime before = civil_from_unix(-1);
  const CivilTime kept = before;
  CHECK(unix_from_civil(before) == -1);
  CHECK(before == kept);

  CivilTime after = civil_from_unix(kMaxCivilUnix);
  after.sec += 1;
  const CivilTime kept_after = after;
  CHECK(unix_from_civil(after) == -1);
  CHECK(after == kept_after);

  CivilTime last = civil_from_unix(kMaxCivilUnix);
  CHECK(unix_from_civil(last) == kMaxCivilUnix);

  CivilTime extreme;
  extreme.year = 2'000'000'000;  // no overflow on the way
  CHECK(unix_from_civil(extreme) == -1);
  extreme.year = -2'000'000'000;
  CHECK(unix_from_civil(extreme) == -1);
}

TEST_CASE("the zone of a format is pinned to UTC", "[os_time]") {
  CHECK(pinned("%Y-%m-%d %H:%M:%S") == "%Y-%m-%d %H:%M:%S");
  CHECK(pinned("%Z") == "UTC");
  CHECK(pinned("%z") == "+0000");
  CHECK(pinned("%H:%M %Z (%z)") == "%H:%M UTC (+0000)");
  CHECK(pinned("%%Z") == "%%Z");  // a percent sign and a Z
  CHECK(pinned("%%%Z") == "%%UTC");
  CHECK(pinned("100%") == "100%");
  CHECK(pinned("") == "");
  CHECK(pinned("plain") == "plain");
}

TEST_CASE("a pinned format that does not fit is refused", "[os_time]") {
  std::array<char, 3> small{};
  CHECK_FALSE(pin_zone_in_format("%Z", small));    // "UTC" and the zero do not fit
  CHECK(pin_zone_in_format("%a", small) == 2);     // "%a" and the zero fit
  CHECK_FALSE(pin_zone_in_format("abcd", small));  // no room for the zero
  CHECK_FALSE(pin_zone_in_format("x", std::span<char>{}));
}

TEST_CASE("a zone conversion is found only as a conversion", "[os_time]") {
  CHECK(format_has_zone("%Z"));
  CHECK(format_has_zone("%H %z"));
  CHECK(format_has_zone("%%%Z"));
  CHECK_FALSE(format_has_zone("%%Z"));
  CHECK_FALSE(format_has_zone("Z z"));
  CHECK_FALSE(format_has_zone("%"));
  CHECK_FALSE(format_has_zone(""));
}

TEST_CASE("the os table and its call sites are found", "[os_resolver]") {
  PeBuilder pe;
  const auto slots = mf3::test::add_os_time(pe);

  const char* step = nullptr;
  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase, &step);

  INFO((step != nullptr ? step : ""));
  REQUIRE(found);
  CHECK(found->os_clock == mf3::test::kOsClock);
  CHECK(found->os_time == mf3::test::kOsTime);
  CHECK(found->os_date == mf3::test::kOsDate);
  CHECK(found->os_getenv == mf3::test::kOsGetenv);
  CHECK(found->local_time == mf3::test::kLocalTime);
  REQUIRE(found->clock.count == 1);
  CHECK(found->clock.rva[0] == mf3::test::kClockSite);
  REQUIRE(found->time_in_time.count == 1);
  CHECK(found->time_in_time.rva[0] == mf3::test::kTimeInTimeSite);
  REQUIRE(found->mktime.count == 1);
  CHECK(found->mktime.rva[0] == mf3::test::kMktimeSite);
  REQUIRE(found->time_in_date.count == 1);
  CHECK(found->time_in_date.rva[0] == mf3::test::kTimeInDateSite);
  REQUIRE(found->strftime.count == 1);
  CHECK(found->strftime.rva[0] == mf3::test::kStrftimeSite);
  REQUIRE(found->local.count == 1);
  CHECK(found->local.rva[0] == mf3::test::kLocalSite);
  REQUIRE(found->getenv.count == 1);
  CHECK(found->getenv.rva[0] == mf3::test::kGetenvSite);
  CHECK(found->gmtime_slot == slots.gmtime);
}

TEST_CASE("every call of an import in a function is a site", "[os_resolver]") {
  PeBuilder pe;
  const auto slots = mf3::test::add_os_time(pe);
  pe.call_import(mf3::test::kOsClock + 0x30, slots.clock);
  pe.call_import(mf3::test::kOsTime + 0x40, slots.time);

  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase);

  REQUIRE(found);
  REQUIRE(found->clock.count == 2);
  CHECK(found->clock.rva[0] == mf3::test::kClockSite);
  CHECK(found->clock.rva[1] == mf3::test::kOsClock + 0x30);
  REQUIRE(found->time_in_time.count == 2);
  CHECK(found->time_in_date.count == 1);  // os.date is separate
}

TEST_CASE("a function with too many calls of one import is not trusted", "[os_resolver]") {
  PeBuilder pe;
  const auto slots = mf3::test::add_os_time(pe);
  for (std::uint32_t i = 1; i <= CallSites::kMax; ++i) {
    pe.call_import(mf3::test::kOsClock + 0x08 + 8 * i, slots.clock);
  }

  const char* step = nullptr;
  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase, &step);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::NotFound);
  CHECK(std::string(step) == "clock call in os.clock");
}

TEST_CASE("a missing call site fails closed", "[os_resolver]") {
  const auto without = [](std::uint32_t site) {
    PeBuilder pe;
    mf3::test::add_os_time(pe);
    pe.put8(site, 0x90);  // no longer a call
    pe.put8(site + 1, 0x90);
    return resolve_os_time_targets(pe.bytes(), kOsBase);
  };
  CHECK_FALSE(without(mf3::test::kClockSite));
  CHECK_FALSE(without(mf3::test::kTimeInTimeSite));
  CHECK_FALSE(without(mf3::test::kMktimeSite));
  CHECK_FALSE(without(mf3::test::kTimeInDateSite));
  CHECK_FALSE(without(mf3::test::kStrftimeSite));
  CHECK_FALSE(without(mf3::test::kLocalSite));
  CHECK_FALSE(without(mf3::test::kGmtimeSite));
  CHECK_FALSE(without(mf3::test::kWrapperSite));
  CHECK_FALSE(without(mf3::test::kLocalCallSite));
  CHECK_FALSE(without(mf3::test::kGetenvSite));
}

TEST_CASE("without the table nothing is found", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  pe.put8(mf3::test::kOsNames, 'x');  // "clock" becomes "xlock"

  const char* step = nullptr;
  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase, &step);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::NotFound);
  CHECK(std::string(step) == "os library table");
}

TEST_CASE("a table that misses a needed name is not the os library", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  pe.put8(mf3::test::kOsNames + 0x50, 'x');  // "getenv" becomes "xetenv"

  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::NotFound);
}

TEST_CASE("a table without its null entry is refused", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  // Make the entry after "tmpname" a 12th, valid-looking one that never ends.
  for (std::uint32_t i = 0; i < 40; ++i) {
    const std::uint32_t at = mf3::test::kOsTable + 16 * (11 + i);
    pe.put64(at, kOsBase + mf3::test::kOsNames);
    pe.put64(at + 8, kOsBase + mf3::test::kOsClock);
  }

  CHECK_FALSE(resolve_os_time_targets(pe.bytes(), kOsBase));
}

TEST_CASE("two os tables are ambiguous", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  constexpr std::uint32_t kCopy = mf3::test::kOsData + 0x200;
  for (std::uint32_t i = 0; i < 12 * 16; ++i) {
    pe.put8(kCopy + i, std::to_integer<std::uint32_t>(pe.bytes().at(mf3::test::kOsTable + i)));
  }

  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::Ambiguous);
}

TEST_CASE("pointers relative to another base do not resolve", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);

  CHECK_FALSE(resolve_os_time_targets(pe.bytes(), kOsBase + 0x10000));
}

TEST_CASE("the local calendar function must belong to os.date alone", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  pe.call(mf3::test::kOsGetenv + 0x40, mf3::test::kLocalTime);  // a second caller

  const char* step = nullptr;
  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase, &step);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::Ambiguous);
  CHECK(std::string(step) == "the local calendar function has other callers");
}

TEST_CASE("two local calendar candidates are ambiguous", "[os_resolver]") {
  PeBuilder pe;
  const auto slots = mf3::test::add_os_time(pe);
  // os.date also calls a second function that calls _localtime64.
  pe.function(mf3::test::kOtherOsFunction + 0x80, mf3::test::kOtherOsFunction + 0xE0);
  pe.call_import(mf3::test::kOtherOsFunction + 0x88, slots.localtime);
  pe.call(mf3::test::kOsDate + 0x50, mf3::test::kOtherOsFunction + 0x80);

  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::Ambiguous);
}

TEST_CASE("an image without a CRT import is not resolved", "[os_resolver]") {
  PeBuilder pe;
  mf3::test::add_os_time(pe);
  pe.text(mf3::test::kRdata + 0x240 + 0x20 * 6 + 2, "xxxxxx");  // the import of getenv is renamed

  const char* step = nullptr;
  const auto found = resolve_os_time_targets(pe.bytes(), kOsBase, &step);

  REQUIRE_FALSE(found);
  CHECK(found.error() == Errc::NotFound);
  CHECK(std::string(step) == "CRT imports");
}
