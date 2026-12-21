#include "core/time.hpp"

#include <chrono>
#include <cstdio>

namespace sentinel::core {
namespace {

constexpr std::int64_t kMsPerSecond = 1000;
constexpr std::int64_t kMsPerMinute = 60 * kMsPerSecond;
constexpr std::int64_t kMsPerHour = 60 * kMsPerMinute;
constexpr std::int64_t kMsPerDay = 24 * kMsPerHour;

std::int64_t floor_div(std::int64_t value, std::int64_t divisor) {
  std::int64_t quotient = value / divisor;
  if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) {
    --quotient;
  }
  return quotient;
}

struct CivilDateTime {
  int year = 1970;
  int month = 1;
  int day = 1;
  int hour = 0;
  int minute = 0;
  int second = 0;
};

// Days since 1970-01-01 from a proleptic Gregorian date (Howard Hinnant's algorithm).
std::int64_t days_from_civil(int year, int month, int day) {
  const std::int64_t y = static_cast<std::int64_t>(year) - (month <= 2 ? 1 : 0);
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const std::int64_t yoe = y - era * 400;  // [0, 399]
  const std::int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;  // [0, 365]
  const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;  // [0, 146096]
  return era * 146097 + doe - 719468;
}

CivilDateTime civil_from_days(std::int64_t days) {
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const std::int64_t doe = days - era * 146097;  // [0, 146096]
  const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;  // [0, 399]
  const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);                // [0, 365]
  const std::int64_t mp = (5 * doy + 2) / 153;                                     // [0, 11]
  const std::int64_t d = doy - (153 * mp + 2) / 5 + 1;                             // [1, 31]
  const std::int64_t m = mp + (mp < 10 ? 3 : -9);                                  // [1, 12]

  CivilDateTime out;
  out.year = static_cast<int>(static_cast<std::int64_t>(era * 400) + yoe + (m <= 2 ? 1 : 0));
  out.month = static_cast<int>(m);
  out.day = static_cast<int>(d);
  return out;
}

// Splits a millisecond timestamp into civil date/time and millisecond-of-second.
CivilDateTime split_ms(std::int64_t total_ms, int& millis) {
  const std::int64_t days = floor_div(total_ms, kMsPerDay);
  const std::int64_t ms_of_day = total_ms - days * kMsPerDay;
  CivilDateTime civil = civil_from_days(days);
  civil.hour = static_cast<int>(ms_of_day / kMsPerHour);
  civil.minute = static_cast<int>((ms_of_day % kMsPerHour) / kMsPerMinute);
  civil.second = static_cast<int>((ms_of_day % kMsPerMinute) / kMsPerSecond);
  millis = static_cast<int>(ms_of_day % kMsPerSecond);
  return civil;
}

std::string format_parts(const CivilDateTime& civil, int millis) {
  char buffer[64];
  const int written = std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02d.%03d",
                                    civil.year, civil.month, civil.day, civil.hour, civil.minute,
                                    civil.second, millis);
  if (written < 0) {
    return {};
  }
  return std::string(buffer, static_cast<std::size_t>(written));
}

bool parse_digits(std::string_view text, std::size_t pos, std::size_t count, int& out) {
  if (pos + count > text.size()) {
    return false;
  }
  int value = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const char c = text[pos + i];
    if (c < '0' || c > '9') {
      return false;
    }
    value = value * 10 + (c - '0');
  }
  out = value;
  return true;
}

}  // namespace

UtcMs utc_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

MonoMs mono_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool is_valid_date(int year, int month, int day) {
  if (month < 1 || month > 12 || day < 1) {
    return false;
  }
  static constexpr int kDaysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int max_day = kDaysInMonth[month - 1];
  const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
  if (month == 2 && leap) {
    max_day = 29;
  }
  return day <= max_day;
}

bool is_valid_iana_timezone(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  try {
    const std::chrono::time_zone* zone = std::chrono::locate_zone(std::string(name));
    return zone != nullptr;
  } catch (const std::exception&) {
    return false;
  }
}

Result<int> utc_offset_minutes_at(UtcMs utc_ms, std::string_view timezone) {
  try {
    const std::chrono::time_zone* zone = std::chrono::locate_zone(std::string(timezone));
    const auto instant =
        std::chrono::sys_time<std::chrono::milliseconds>(std::chrono::milliseconds{utc_ms});
    const std::chrono::sys_info info = zone->get_info(instant);
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::minutes>(info.offset).count());
  } catch (const std::exception&) {
    return Result<int>::failure(ErrorCode::invalid_argument,
                                "unknown IANA timezone '" + std::string(timezone) + "'", "time");
  }
}

Result<std::string> format_local_ms(UtcMs utc_ms, std::string_view timezone) {
  const Result<int> offset = utc_offset_minutes_at(utc_ms, timezone);
  if (!offset) {
    return offset.error();
  }
  return format_with_offset_ms(utc_ms, offset.value());
}

Result<std::string> local_date_path(UtcMs utc_ms, std::string_view timezone) {
  const Result<int> offset = utc_offset_minutes_at(utc_ms, timezone);
  if (!offset) {
    return offset.error();
  }
  int millis = 0;
  const CivilDateTime civil =
      split_ms(utc_ms + static_cast<std::int64_t>(offset.value()) * kMsPerMinute, millis);
  char buffer[32];
  const int written =
      std::snprintf(buffer, sizeof(buffer), "%04d/%02d/%02d", civil.year, civil.month, civil.day);
  if (written < 0) {
    return Result<std::string>::failure(ErrorCode::internal_error,
                                        "cannot format local date path", "time");
  }
  return std::string(buffer, static_cast<std::size_t>(written));
}

std::string format_utc_ms(UtcMs utc_ms) {
  int millis = 0;
  const CivilDateTime civil = split_ms(utc_ms, millis);
  return format_parts(civil, millis) + "Z";
}

std::string format_with_offset_ms(UtcMs utc_ms, int offset_minutes) {
  const std::int64_t shifted = utc_ms + static_cast<std::int64_t>(offset_minutes) * kMsPerMinute;
  int millis = 0;
  const CivilDateTime civil = split_ms(shifted, millis);
  const char sign = offset_minutes < 0 ? '-' : '+';
  const int abs_minutes = offset_minutes < 0 ? -offset_minutes : offset_minutes;

  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%c%02d:%02d", sign, abs_minutes / 60, abs_minutes % 60);
  return format_parts(civil, millis) + buffer;
}

Result<UtcMs> parse_utc_ms(std::string_view text) {
  // Minimum: "YYYY-MM-DDTHH:MM:SSZ" (20 chars).
  if (text.size() < 20) {
    return Result<UtcMs>::failure(ErrorCode::parse_error,
                                  "timestamp too short; expected YYYY-MM-DDTHH:MM:SS[.fff]Z",
                                  "time");
  }
  if (text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' || text[16] != ':') {
    return Result<UtcMs>::failure(ErrorCode::parse_error, "invalid timestamp separators", "time");
  }

  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  const bool digits_ok = parse_digits(text, 0, 4, year) && parse_digits(text, 5, 2, month) &&
                         parse_digits(text, 8, 2, day) && parse_digits(text, 11, 2, hour) &&
                         parse_digits(text, 14, 2, minute) && parse_digits(text, 17, 2, second);
  if (!digits_ok) {
    return Result<UtcMs>::failure(ErrorCode::parse_error, "non-digit characters in timestamp",
                                  "time");
  }
  if (year < 1970 || year > 9999 || !is_valid_date(year, month, day)) {
    return Result<UtcMs>::failure(ErrorCode::parse_error, "invalid calendar date", "time");
  }
  if (hour > 23 || minute > 59 || second > 59) {
    return Result<UtcMs>::failure(ErrorCode::parse_error, "time of day out of range", "time");
  }

  std::size_t pos = 19;  // index of the character right after seconds
  int millis = 0;
  if (pos < text.size() && text[pos] == '.') {
    ++pos;
    std::size_t digits = 0;
    int fraction = 0;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
      if (digits == 3) {
        return Result<UtcMs>::failure(ErrorCode::parse_error,
                                      "fractional seconds must have 1-3 digits", "time");
      }
      fraction = fraction * 10 + (text[pos] - '0');
      ++digits;
      ++pos;
    }
    if (digits == 0) {
      return Result<UtcMs>::failure(ErrorCode::parse_error, "missing fractional seconds", "time");
    }
    if (digits == 1) {
      fraction *= 100;
    } else if (digits == 2) {
      fraction *= 10;
    }
    millis = fraction;
  }

  if (pos >= text.size() || text[pos] != 'Z') {
    return Result<UtcMs>::failure(ErrorCode::parse_error,
                                  "timestamp must end with 'Z' (UTC)", "time");
  }
  if (pos + 1 != text.size()) {
    return Result<UtcMs>::failure(ErrorCode::parse_error, "trailing characters after timestamp",
                                  "time");
  }

  const std::int64_t days = days_from_civil(year, month, day);
  const std::int64_t total_ms = days * kMsPerDay + static_cast<std::int64_t>(hour) * kMsPerHour +
                                static_cast<std::int64_t>(minute) * kMsPerMinute +
                                static_cast<std::int64_t>(second) * kMsPerSecond + millis;
  return total_ms;
}

}  // namespace sentinel::core
