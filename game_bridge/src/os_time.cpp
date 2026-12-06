#include "mf3/bridge/os_time.hpp"

#include <algorithm>

namespace mf3::bridge {
namespace {

constexpr std::int64_t kSecondsPerDay = 86400;
constexpr std::int64_t kMonthsPerYear = 12;
constexpr std::int64_t kBaseYear = 1900;
constexpr std::int64_t kThursday = 4;  // 1970-01-01

// Floor division and modulo (the C++ operators round towards zero).
constexpr std::int64_t floor_div(std::int64_t a, std::int64_t b) noexcept {
  const std::int64_t q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
constexpr std::int64_t floor_mod(std::int64_t a, std::int64_t b) noexcept {
  return a - floor_div(a, b) * b;
}

// Days from 1970-01-01 to the civil date, month 1..12 (proleptic Gregorian calendar).
constexpr std::int64_t days_from_civil(std::int64_t year, std::int64_t month,
                                       std::int64_t day) noexcept {
  year -= month <= 2 ? 1 : 0;
  const std::int64_t era = floor_div(year, 400);
  const std::int64_t year_of_era = year - era * 400;  // 0..399
  const std::int64_t day_of_year =
      (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;  // 0..365
  const std::int64_t day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

struct Date {
  std::int64_t year;
  std::int64_t month;  // 1..12
  std::int64_t day;    // 1..31
};

constexpr Date civil_from_days(std::int64_t days) noexcept {
  days += 719468;
  const std::int64_t era = floor_div(days, 146097);
  const std::int64_t day_of_era = days - era * 146097;  // 0..146096
  const std::int64_t year_of_era =
      (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  const std::int64_t day_of_year =
      day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const std::int64_t mp = (5 * day_of_year + 2) / 153;  // 0 = March
  const std::int64_t day = day_of_year - (153 * mp + 2) / 5 + 1;
  const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
  return {.year = year_of_era + era * 400 + (month <= 2 ? 1 : 0), .month = month, .day = day};
}

}  // namespace

std::int64_t game_time_ms(std::uint64_t updates) noexcept {
  // Far beyond any real game (2^62 / 50 updates), but never signed overflow.
  constexpr std::uint64_t kMaxUpdates = (std::uint64_t{1} << 62U) / kGameMsPerUpdate;
  return static_cast<std::int64_t>(std::min(updates, kMaxUpdates)) * kGameMsPerUpdate;
}

std::int64_t game_unix_time(std::uint64_t updates) noexcept {
  return kGameEpochUnix + game_time_ms(updates) / 1000;
}

std::int32_t game_clock_ticks(std::uint64_t updates) noexcept {
  constexpr std::int64_t kRange = std::int64_t{1} << 31U;
  return static_cast<std::int32_t>(game_time_ms(updates) % kRange);
}

CivilTime civil_from_unix(std::int64_t unix_time) noexcept {
  const std::int64_t days = floor_div(unix_time, kSecondsPerDay);
  const std::int64_t second_of_day = unix_time - days * kSecondsPerDay;
  const Date date = civil_from_days(days);
  CivilTime time;
  time.sec = static_cast<std::int32_t>(second_of_day % 60);
  time.min = static_cast<std::int32_t>(second_of_day / 60 % 60);
  time.hour = static_cast<std::int32_t>(second_of_day / 3600);
  time.mday = static_cast<std::int32_t>(date.day);
  time.mon = static_cast<std::int32_t>(date.month - 1);
  time.year = static_cast<std::int32_t>(date.year - kBaseYear);
  time.wday = static_cast<std::int32_t>(floor_mod(days + kThursday, 7));
  time.yday = static_cast<std::int32_t>(days - days_from_civil(date.year, 1, 1));
  time.isdst = 0;
  return time;
}

std::int64_t unix_from_civil(CivilTime& time) noexcept {
  // Months first, so that "month 14" is February of the next year; then the days
  // (day 0 is the last day of the month before) and the clock fields are plain
  // seconds. Every input is an int32, so the sums stay far inside int64.
  const auto months = std::int64_t{time.mon};
  const std::int64_t year = kBaseYear + time.year + floor_div(months, kMonthsPerYear);
  const std::int64_t month = floor_mod(months, kMonthsPerYear) + 1;
  const std::int64_t days = days_from_civil(year, month, 1) + (std::int64_t{time.mday} - 1);
  const std::int64_t result = days * kSecondsPerDay + std::int64_t{time.hour} * 3600 +
                              std::int64_t{time.min} * 60 + std::int64_t{time.sec};
  if (result < 0 || result > kMaxCivilUnix) return -1;
  time = civil_from_unix(result);
  return result;
}

bool format_has_zone(std::string_view format) noexcept {
  for (std::size_t i = 0; i + 1 < format.size(); ++i) {
    if (format[i] != '%') continue;
    if (format[i + 1] == 'Z' || format[i + 1] == 'z') return true;
    ++i;  // the converted character is not the start of another conversion
  }
  return false;
}

std::optional<std::size_t> pin_zone_in_format(std::string_view format,
                                              std::span<char> out) noexcept {
  std::size_t used = 0;
  const auto put = [&](std::string_view text) {
    if (out.size() - used <= text.size()) return false;  // keeps room for the zero
    std::ranges::copy(text, out.begin() + static_cast<std::ptrdiff_t>(used));
    used += text.size();
    return true;
  };
  if (out.empty()) return std::nullopt;
  for (std::size_t i = 0; i < format.size(); ++i) {
    const char c = format[i];
    if (c != '%' || i + 1 == format.size()) {
      if (!put(format.substr(i, 1))) return std::nullopt;
      continue;
    }
    const char conversion = format[++i];
    const std::string_view replacement = conversion == 'Z'   ? "UTC"
                                         : conversion == 'z' ? "+0000"
                                                             : std::string_view{};
    if (!replacement.empty()) {
      if (!put(replacement)) return std::nullopt;
    } else if (!put(format.substr(i - 1, 2))) {
      return std::nullopt;
    }
  }
  out[used] = '\0';
  return used;
}

}  // namespace mf3::bridge
