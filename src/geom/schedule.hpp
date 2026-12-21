#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"

namespace sentinel::geom {

enum class CalendarMode { exclude, include_only };

// One local wall-clock window [start_minute, end_minute); end <= start spans
// midnight into the following local day (Section 6.7).
struct ScheduleWindow {
  int start_minute = 0;  // 0..1439
  int end_minute = 0;    // 0..1439
};

// Parsed schedule definition (Section 6.7 / site-config.schema.json).
struct ScheduleSpec {
  std::string id;
  std::string timezone;  // IANA timezone id
  // Index 0 = Monday .. 6 = Sunday. Refers to the local day the window starts.
  std::array<bool, 7> days{true, true, true, true, true, true, true};
  std::vector<ScheduleWindow> windows;
  bool full_day = false;
  std::set<std::string> include_dates;  // "YYYY-MM-DD" local dates
  std::set<std::string> exclude_dates;  // "YYYY-MM-DD" local dates
  bool uses_calendar = false;           // calendar == "site_holidays"
  CalendarMode calendar_mode = CalendarMode::exclude;
  std::set<std::string> calendar_dates;  // resolved holiday local dates
};

// Parses "HH:MM" into minutes since local midnight; nullopt for invalid input.
std::optional<int> parse_time_of_day(std::string_view text);

// Parses "YYYY-MM-DD" and returns the weekday (0 = Monday .. 6 = Sunday);
// nullopt for invalid dates.
std::optional<int> weekday_from_iso_date(std::string_view iso_date);

// Evaluates a schedule in its local timezone for UTC timestamps. Times are
// local wall-clock: boundaries are inclusive at start and exclusive at end;
// overnight windows use the start day for the `days` filter; exclude_dates
// suppress the whole local day (including the early-morning tail of a
// previous-day window); include_dates force-match the start date; DST
// spring-forward gaps are skipped and fall-back ambiguous wall times match only
// on their first occurrence. A schedule with the reserved id "always" is never
// compiled: callers treat "always" as unconditionally active.
class Schedule {
 public:
  static core::Result<Schedule> compile(ScheduleSpec spec);

  [[nodiscard]] bool active_at(std::int64_t utc_ms) const;
  [[nodiscard]] const ScheduleSpec& spec() const noexcept { return spec_; }

 private:
  ScheduleSpec spec_;
  const std::chrono::time_zone* zone_ = nullptr;
};

}  // namespace sentinel::geom
