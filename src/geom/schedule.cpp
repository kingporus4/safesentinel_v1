#include "geom/schedule.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>

#include "core/time.hpp"

namespace sentinel::geom {
namespace {

using core::Error;
using core::ErrorCode;

constexpr std::int64_t kMinutesPerDay = 1440;
constexpr std::int64_t kMsPerMinute = 60000;
constexpr std::int64_t kMsPerDay = kMinutesPerDay * kMsPerMinute;

std::int64_t floor_div(std::int64_t value, std::int64_t divisor) {
  std::int64_t quotient = value / divisor;
  if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) {
    --quotient;
  }
  return quotient;
}

std::int64_t days_from_civil(int year, int month, int day) {
  const std::int64_t y = static_cast<std::int64_t>(year) - (month <= 2 ? 1 : 0);
  const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
  const std::int64_t yoe = y - era * 400;
  const std::int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

struct CivilDate {
  int year = 1970;
  int month = 1;
  int day = 1;
};

CivilDate civil_from_days(std::int64_t days) {
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const std::int64_t doe = days - era * 146097;
  const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const std::int64_t mp = (5 * doy + 2) / 153;
  CivilDate date;
  date.day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
  date.month = static_cast<int>(mp + (mp < 10 ? 3 : -9));
  date.year = static_cast<int>(era * 400 + yoe + (date.month <= 2 ? 1 : 0));
  return date;
}

std::string iso_date_from_days(std::int64_t days) {
  const CivilDate date = civil_from_days(days);
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02d", date.year, date.month, date.day);
  return std::string(buffer);
}

int weekday_from_days(std::int64_t days) {
  const std::int64_t rem = ((days % 7) + 7) % 7;
  return static_cast<int>((rem + 3) % 7);  // 1970-01-01 was a Thursday (index 3)
}

bool parse_iso_date(std::string_view text, int& days_out) {
  if (text.size() != 10 || text[4] != '-' || text[7] != '-') {
    return false;
  }
  int year = 0;
  int month = 0;
  int day = 0;
  const auto digits = [&text](std::size_t pos, int count, int& out) {
    int value = 0;
    for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
      const char c = text[pos + i];
      if (c < '0' || c > '9') {
        return false;
      }
      value = value * 10 + (c - '0');
    }
    out = value;
    return true;
  };
  if (!digits(0, 4, year) || !digits(5, 2, month) || !digits(8, 2, day) ||
      !core::is_valid_date(year, month, day)) {
    return false;
  }
  days_out = static_cast<int>(days_from_civil(year, month, day));
  return true;
}

bool is_overnight(const ScheduleWindow& window) {
  return window.end_minute <= window.start_minute;
}

}  // namespace

std::optional<int> parse_time_of_day(std::string_view text) {
  if (text.size() != 5 || text[2] != ':') {
    return std::nullopt;
  }
  int hour = 0;
  int minute = 0;
  for (std::size_t i = 0; i < 5; ++i) {
    if (i == 2) {
      continue;
    }
    const char c = text[i];
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    if (i < 2) {
      hour = hour * 10 + (c - '0');
    } else {
      minute = minute * 10 + (c - '0');
    }
  }
  if (hour > 23 || minute > 59) {
    return std::nullopt;
  }
  return hour * 60 + minute;
}

std::optional<int> weekday_from_iso_date(std::string_view iso_date) {
  int days = 0;
  if (!parse_iso_date(iso_date, days)) {
    return std::nullopt;
  }
  return weekday_from_days(days);
}

core::Result<Schedule> Schedule::compile(ScheduleSpec spec) {
  if (spec.id.empty()) {
    return Error{ErrorCode::invalid_argument, "schedule id must not be empty", "schedule"};
  }
  if (!core::is_valid_iana_timezone(spec.timezone)) {
    return Error{ErrorCode::invalid_argument,
                 "unknown IANA timezone '" + spec.timezone + "'", spec.id};
  }
  if (!spec.full_day) {
    if (spec.windows.empty()) {
      return Error{ErrorCode::invalid_argument,
                   "schedule must define windows or set full_day", spec.id};
    }
    for (const ScheduleWindow& window : spec.windows) {
      if (window.start_minute < 0 || window.start_minute >= kMinutesPerDay ||
          window.end_minute < 0 || window.end_minute >= kMinutesPerDay) {
        return Error{ErrorCode::invalid_argument, "schedule window is out of range", spec.id};
      }
      if (window.start_minute == window.end_minute) {
        return Error{ErrorCode::invalid_argument,
                     "window start and end must differ unless full_day is set", spec.id};
      }
    }
  }
  try {
    Schedule schedule;
    schedule.zone_ = std::chrono::locate_zone(spec.timezone);
    schedule.spec_ = std::move(spec);
    return schedule;
  } catch (const std::exception& error) {
    return Error{ErrorCode::invalid_argument,
                 std::string("timezone database lookup failed: ") + error.what(), spec.id};
  }
}

bool Schedule::active_at(std::int64_t utc_ms) const {
  if (zone_ == nullptr) {
    return false;
  }
  const auto sys = std::chrono::sys_time<std::chrono::milliseconds>(
      std::chrono::milliseconds{utc_ms});
  const auto local = zone_->to_local(sys);
  // Ambiguous fall-back wall times match only on their first occurrence.
  const auto earliest = zone_->to_sys(local, std::chrono::choose::earliest);
  if (earliest.time_since_epoch().count() != utc_ms) {
    return false;
  }
  const std::int64_t local_ms = local.time_since_epoch().count();
  const std::int64_t local_day = floor_div(local_ms, kMsPerDay);
  const std::int64_t minute_of_day = (local_ms - local_day * kMsPerDay) / kMsPerMinute;
  const std::string current_date = iso_date_from_days(local_day);
  const std::int64_t previous_day = local_day - 1;
  const std::string previous_date = iso_date_from_days(previous_day);

  const auto date_excluded = [this](const std::string& date) {
    if (spec_.exclude_dates.count(date) != 0) {
      return true;
    }
    return spec_.uses_calendar && spec_.calendar_mode == CalendarMode::exclude &&
           spec_.calendar_dates.count(date) != 0;
  };
  const auto date_forced = [this](const std::string& date) {
    if (spec_.include_dates.count(date) != 0) {
      return true;
    }
    return spec_.uses_calendar && spec_.calendar_mode == CalendarMode::include_only &&
           spec_.calendar_dates.count(date) != 0;
  };

  // exclude_dates suppress the entire local day, including early-morning tails
  // of windows started on the previous day.
  if (date_excluded(current_date)) {
    return false;
  }
  const auto date_allowed = [this, &date_forced](std::int64_t day, const std::string& date) {
    if (spec_.uses_calendar && spec_.calendar_mode == CalendarMode::include_only) {
      return spec_.calendar_dates.count(date) != 0 || spec_.include_dates.count(date) != 0;
    }
    if (date_forced(date)) {
      return true;
    }
    const int weekday = weekday_from_days(day);
    return spec_.days[static_cast<std::size_t>(weekday)];
  };

  if (spec_.full_day) {
    return date_allowed(local_day, current_date);
  }

  const bool current_allowed = date_allowed(local_day, current_date);
  if (current_allowed) {
    for (const ScheduleWindow& window : spec_.windows) {
      if (is_overnight(window)) {
        if (minute_of_day >= window.start_minute) {
          return true;
        }
      } else if (minute_of_day >= window.start_minute && minute_of_day < window.end_minute) {
        return true;
      }
    }
  }
  const bool previous_allowed =
      !date_excluded(previous_date) && date_allowed(previous_day, previous_date);
  if (previous_allowed) {
    for (const ScheduleWindow& window : spec_.windows) {
      if (is_overnight(window) && window.end_minute > 0 && minute_of_day < window.end_minute) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace sentinel::geom
