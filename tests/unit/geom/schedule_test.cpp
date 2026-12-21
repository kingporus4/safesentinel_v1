#include "geom/schedule.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>

#include "core/result.hpp"

using sentinel::core::ErrorCode;
using sentinel::geom::CalendarMode;
using sentinel::geom::parse_time_of_day;
using sentinel::geom::Schedule;
using sentinel::geom::ScheduleSpec;
using sentinel::geom::ScheduleWindow;
using sentinel::geom::weekday_from_iso_date;

namespace {

// UTC millisecond instants computed with an independent IANA tz implementation
// (Python zoneinfo) to keep the schedule tests independent of the tz database
// code under test.
constexpr std::int64_t kKolkataMon2159 = 1781540940000;
constexpr std::int64_t kKolkataMon2200 = 1781541000000;
constexpr std::int64_t kKolkataTue0200 = 1781555400000;
constexpr std::int64_t kKolkataTue052959 = 1781567999000;
constexpr std::int64_t kKolkataTue0530 = 1781568000000;
constexpr std::int64_t kKolkataTue2300 = 1781631000000;
constexpr std::int64_t kKolkataWed0200 = 1781641800000;
constexpr std::int64_t kKolkataWed2300 = 1781717400000;
constexpr std::int64_t kKolkataFri2300 = 1781890200000;
constexpr std::int64_t kKolkataSat0200 = 1781901000000;
constexpr std::int64_t kKolkataSun0200 = 1781987400000;
constexpr std::int64_t kKolkataNewYear0030 = 1798743600000;
constexpr std::int64_t kUtcLeapDay2300 = 1835478000000;
constexpr std::int64_t kUtcSatNoon = 1781956800000;
constexpr std::int64_t kUtcFriNoon = 1781870400000;

constexpr std::int64_t kBerlinSpring0030Z = 1774744200000;  // local 01:30 CET
constexpr std::int64_t kBerlinSpring0045Z = 1774745100000;  // local 01:45 CET
constexpr std::int64_t kBerlinSpring0059Z = 1774745940000;  // local 01:59 CET
constexpr std::int64_t kBerlinSpring0100Z = 1774746000000;  // local 03:00 CEST
constexpr std::int64_t kBerlinSpring0105Z = 1774746300000;  // local 03:05 CEST
constexpr std::int64_t kBerlinSpring0115Z = 1774746900000;  // local 03:15 CEST
constexpr std::int64_t kBerlinSpring0129Z = 1774747740000;  // local 03:29 CEST
constexpr std::int64_t kBerlinSpring0130Z = 1774747800000;  // local 03:30 CEST

constexpr std::int64_t kBerlinFall0029Z = 1792888140000;  // local 02:29 CEST (first)
constexpr std::int64_t kBerlinFall0030Z = 1792888200000;  // local 02:30 CEST (first)
constexpr std::int64_t kBerlinFall0130Z = 1792891800000;  // local 02:30 CET (second)

constexpr std::int64_t kNyFall0529Z = 1793510940000;   // local 01:29 EDT (first)
constexpr std::int64_t kNyFall0530Z = 1793511000000;   // local 01:30 EDT (first)
constexpr std::int64_t kNyFall0630Z = 1793514600000;   // local 01:30 EST (second)
constexpr std::int64_t kNySpring0630Z = 1772951400000;  // local 01:30 EST
constexpr std::int64_t kNySpring0700Z = 1772953200000;  // local 03:00 EDT
constexpr std::int64_t kNySpring0730Z = 1772955000000;  // local 03:30 EDT

ScheduleSpec overnight_spec() {
  ScheduleSpec spec;
  spec.id = "night";
  spec.timezone = "Asia/Kolkata";
  spec.windows = {ScheduleWindow{22 * 60, 5 * 60 + 30}};
  return spec;
}

Schedule compiled_or_fail(ScheduleSpec spec) {
  auto compiled = Schedule::compile(std::move(spec));
  EXPECT_TRUE(compiled.ok()) << compiled.error().describe();
  if (compiled.ok()) {
    return compiled.value();
  }
  return Schedule::compile(ScheduleSpec{"fallback", "UTC", {}, {{0, 60}}, false, {}, {}, false,
                                        CalendarMode::exclude, {}})
      .value();
}

}  // namespace

TEST(ScheduleTest, ParsesTimeOfDayAndWeekdays) {
  EXPECT_EQ(parse_time_of_day("00:00"), 0);
  EXPECT_EQ(parse_time_of_day("22:00"), 1320);
  EXPECT_EQ(parse_time_of_day("05:30"), 330);
  EXPECT_EQ(parse_time_of_day("23:59"), 1439);
  EXPECT_FALSE(parse_time_of_day("24:00").has_value());
  EXPECT_FALSE(parse_time_of_day("12:60").has_value());
  EXPECT_FALSE(parse_time_of_day("1:00").has_value());
  EXPECT_FALSE(parse_time_of_day("ab:cd").has_value());

  EXPECT_EQ(weekday_from_iso_date("1970-01-01"), 3);  // Thursday
  EXPECT_EQ(weekday_from_iso_date("2026-06-15"), 0);  // Monday
  EXPECT_EQ(weekday_from_iso_date("2026-06-19"), 4);  // Friday
  EXPECT_EQ(weekday_from_iso_date("2026-06-20"), 5);  // Saturday
  EXPECT_EQ(weekday_from_iso_date("2026-06-21"), 6);  // Sunday
  EXPECT_FALSE(weekday_from_iso_date("2026-02-30").has_value());
  EXPECT_FALSE(weekday_from_iso_date("2026-6-1").has_value());
  EXPECT_FALSE(weekday_from_iso_date("bad").has_value());
}

TEST(ScheduleTest, OvernightWindowBoundaries) {
  const Schedule schedule = compiled_or_fail(overnight_spec());
  EXPECT_FALSE(schedule.active_at(kKolkataMon2159));   // 21:59 local
  EXPECT_TRUE(schedule.active_at(kKolkataMon2200));    // 22:00 inclusive
  EXPECT_TRUE(schedule.active_at(kKolkataTue0200));    // 02:00 next day
  EXPECT_TRUE(schedule.active_at(kKolkataTue052959));  // 05:29:59
  EXPECT_FALSE(schedule.active_at(kKolkataTue0530));   // 05:30 exclusive
}

TEST(ScheduleTest, DaysReferToWindowStartDay) {
  ScheduleSpec monday_only = overnight_spec();
  monday_only.days = {true, false, false, false, false, false, false};
  const Schedule monday = compiled_or_fail(monday_only);
  EXPECT_TRUE(monday.active_at(kKolkataMon2200));
  EXPECT_TRUE(monday.active_at(kKolkataTue0200));  // tail of Monday-start window
  EXPECT_FALSE(monday.active_at(kKolkataTue2300));
  EXPECT_FALSE(monday.active_at(kKolkataWed0200));

  ScheduleSpec tuesday_only = overnight_spec();
  tuesday_only.days = {false, true, false, false, false, false, false};
  const Schedule tuesday = compiled_or_fail(tuesday_only);
  EXPECT_FALSE(tuesday.active_at(kKolkataMon2200));
  EXPECT_FALSE(tuesday.active_at(kKolkataTue0200));  // Monday not in days
  EXPECT_TRUE(tuesday.active_at(kKolkataTue2300));
  EXPECT_TRUE(tuesday.active_at(kKolkataWed0200));
}

TEST(ScheduleTest, FridayNightSpillsIntoSaturday) {
  ScheduleSpec friday_only = overnight_spec();
  friday_only.days = {false, false, false, false, true, false, false};
  const Schedule schedule = compiled_or_fail(friday_only);
  EXPECT_TRUE(schedule.active_at(kKolkataFri2300));  // Friday 23:00 local
  EXPECT_TRUE(schedule.active_at(kKolkataSat0200));  // Saturday 02:00 local
  EXPECT_FALSE(schedule.active_at(kKolkataSun0200));  // Saturday-start window not in days
}

TEST(ScheduleTest, ExcludeDatesSuppressWholeLocalDay) {
  ScheduleSpec spec = overnight_spec();
  spec.exclude_dates = {"2026-06-16"};
  const Schedule schedule = compiled_or_fail(spec);
  EXPECT_TRUE(schedule.active_at(kKolkataMon2200));
  EXPECT_FALSE(schedule.active_at(kKolkataTue0200));  // tail of Monday window on excluded day
  EXPECT_FALSE(schedule.active_at(kKolkataTue2300));  // excluded start day
  EXPECT_FALSE(schedule.active_at(kKolkataWed0200));  // tail of excluded start day
}

TEST(ScheduleTest, IncludeDatesForceMatchRegardlessOfDays) {
  ScheduleSpec spec = overnight_spec();
  spec.days = {true, false, false, false, false, false, false};
  spec.include_dates = {"2026-06-16"};
  const Schedule schedule = compiled_or_fail(spec);
  EXPECT_TRUE(schedule.active_at(kKolkataTue2300));  // included Tuesday
  EXPECT_TRUE(schedule.active_at(kKolkataWed0200));  // tail of included Tuesday
  EXPECT_FALSE(schedule.active_at(kKolkataWed2300));
}

TEST(ScheduleTest, HolidayCalendarExcludeAndIncludeOnlyModes) {
  ScheduleSpec excluded = overnight_spec();
  excluded.uses_calendar = true;
  excluded.calendar_mode = CalendarMode::exclude;
  excluded.calendar_dates = {"2026-06-16"};
  const Schedule exclude_schedule = compiled_or_fail(excluded);
  EXPECT_TRUE(exclude_schedule.active_at(kKolkataMon2200));
  EXPECT_FALSE(exclude_schedule.active_at(kKolkataTue2300));
  EXPECT_FALSE(exclude_schedule.active_at(kKolkataTue0200));

  ScheduleSpec only = overnight_spec();
  only.days = {true, false, false, false, false, false, false};
  only.uses_calendar = true;
  only.calendar_mode = CalendarMode::include_only;
  only.calendar_dates = {"2026-06-16"};
  const Schedule include_schedule = compiled_or_fail(only);
  EXPECT_FALSE(include_schedule.active_at(kKolkataMon2200));  // Monday not a holiday
  EXPECT_TRUE(include_schedule.active_at(kKolkataTue2300));   // holiday Tuesday forced
  EXPECT_TRUE(include_schedule.active_at(kKolkataWed0200));   // tail of holiday window
  EXPECT_FALSE(include_schedule.active_at(kKolkataWed2300));
}

TEST(ScheduleTest, FullDaySchedule) {
  ScheduleSpec weekend;
  weekend.id = "weekend";
  weekend.timezone = "UTC";
  weekend.full_day = true;
  weekend.days = {false, false, false, false, false, true, true};
  const Schedule schedule = compiled_or_fail(weekend);
  EXPECT_TRUE(schedule.active_at(kUtcSatNoon));
  EXPECT_FALSE(schedule.active_at(kUtcFriNoon));

  ScheduleSpec every_day;
  every_day.id = "always_full";
  every_day.timezone = "UTC";
  every_day.full_day = true;
  const Schedule all = compiled_or_fail(every_day);
  EXPECT_TRUE(all.active_at(kUtcLeapDay2300));
  EXPECT_TRUE(all.active_at(kUtcFriNoon));
}

TEST(ScheduleTest, YearRolloverAndLeapDay) {
  ScheduleSpec spec = overnight_spec();
  spec.days = {true, true, true, true, true, true, true};
  const Schedule kolkata = compiled_or_fail(spec);
  // 2027-01-01 00:30 IST is the tail of the 2026-12-31 22:00 window.
  EXPECT_TRUE(kolkata.active_at(kKolkataNewYear0030));

  ScheduleSpec utc_spec = overnight_spec();
  utc_spec.timezone = "UTC";
  utc_spec.windows = {ScheduleWindow{22 * 60, 5 * 60 + 30}};
  const Schedule utc = compiled_or_fail(utc_spec);
  EXPECT_TRUE(utc.active_at(kUtcLeapDay2300));  // 2028-02-29 23:00 UTC
}

TEST(ScheduleTest, DstSpringForwardSkipsNonexistentLocalTimes) {
  ScheduleSpec gap_spec;
  gap_spec.id = "gap";
  gap_spec.timezone = "Europe/Berlin";
  gap_spec.windows = {ScheduleWindow{2 * 60, 3 * 60}};  // 02:00-03:00 does not exist 2026-03-29
  const Schedule gap = compiled_or_fail(gap_spec);
  EXPECT_FALSE(gap.active_at(kBerlinSpring0030Z));  // 01:30 CET
  EXPECT_FALSE(gap.active_at(kBerlinSpring0045Z));  // 01:45 CET
  EXPECT_FALSE(gap.active_at(kBerlinSpring0100Z));  // 03:00 CEST (end exclusive)
  EXPECT_FALSE(gap.active_at(kBerlinSpring0115Z));  // 03:15 CEST
  EXPECT_FALSE(gap.active_at(kBerlinSpring0130Z));  // 03:30 CEST

  ScheduleSpec spanning;
  spanning.id = "spanning";
  spanning.timezone = "Europe/Berlin";
  spanning.windows = {ScheduleWindow{1 * 60 + 30, 3 * 60 + 30}};  // 01:30-03:30
  const Schedule spanning_schedule = compiled_or_fail(spanning);
  EXPECT_TRUE(spanning_schedule.active_at(kBerlinSpring0030Z));   // 01:30 CET start
  EXPECT_TRUE(spanning_schedule.active_at(kBerlinSpring0059Z));   // 01:59 CET
  EXPECT_TRUE(spanning_schedule.active_at(kBerlinSpring0105Z));   // 03:05 CEST
  EXPECT_TRUE(spanning_schedule.active_at(kBerlinSpring0129Z));   // 03:29 CEST
  EXPECT_FALSE(spanning_schedule.active_at(kBerlinSpring0130Z));  // 03:30 CEST end
}

TEST(ScheduleTest, DstFallBackAmbiguousTimesMatchOnce) {
  ScheduleSpec berlin;
  berlin.id = "berlin_ambiguous";
  berlin.timezone = "Europe/Berlin";
  berlin.windows = {ScheduleWindow{2 * 60 + 15, 2 * 60 + 45}};  // 02:15-02:45
  const Schedule berlin_schedule = compiled_or_fail(berlin);
  EXPECT_TRUE(berlin_schedule.active_at(kBerlinFall0029Z));   // 02:29 CEST first occurrence
  EXPECT_TRUE(berlin_schedule.active_at(kBerlinFall0030Z));   // 02:30 CEST first occurrence
  EXPECT_FALSE(berlin_schedule.active_at(kBerlinFall0130Z));  // 02:30 CET second occurrence

  ScheduleSpec new_york;
  new_york.id = "ny_ambiguous";
  new_york.timezone = "America/New_York";
  new_york.windows = {ScheduleWindow{1 * 60 + 15, 1 * 60 + 45}};  // 01:15-01:45
  const Schedule ny_schedule = compiled_or_fail(new_york);
  EXPECT_TRUE(ny_schedule.active_at(kNyFall0529Z));   // 01:29 EDT first
  EXPECT_TRUE(ny_schedule.active_at(kNyFall0530Z));   // 01:30 EDT first
  EXPECT_FALSE(ny_schedule.active_at(kNyFall0630Z));  // 01:30 EST second

  ScheduleSpec ny_gap;
  ny_gap.id = "ny_gap";
  ny_gap.timezone = "America/New_York";
  ny_gap.windows = {ScheduleWindow{2 * 60, 3 * 60}};  // 02:00-03:00 skipped on 2026-03-08
  const Schedule ny_gap_schedule = compiled_or_fail(ny_gap);
  EXPECT_FALSE(ny_gap_schedule.active_at(kNySpring0630Z));  // 01:30 EST
  EXPECT_FALSE(ny_gap_schedule.active_at(kNySpring0700Z));  // 03:00 EDT end exclusive
  EXPECT_FALSE(ny_gap_schedule.active_at(kNySpring0730Z));  // 03:30 EDT
}

TEST(ScheduleTest, CompileValidatesInputs) {
  {
    auto compiled = Schedule::compile(overnight_spec());
    ASSERT_TRUE(compiled.ok()) << compiled.error().describe();
    EXPECT_EQ(compiled.value().spec().id, "night");
  }
  {
    ScheduleSpec bad = overnight_spec();
    bad.timezone = "Mars/Phobos";
    const auto compiled = Schedule::compile(bad);
    ASSERT_FALSE(compiled.ok());
    EXPECT_EQ(compiled.error().code, ErrorCode::invalid_argument);
  }
  {
    ScheduleSpec bad;
    bad.id = "";
    bad.timezone = "UTC";
    const auto compiled = Schedule::compile(bad);
    ASSERT_FALSE(compiled.ok());
  }
  {
    ScheduleSpec bad;
    bad.id = "empty";
    bad.timezone = "UTC";
    const auto compiled = Schedule::compile(bad);
    ASSERT_FALSE(compiled.ok());
  }
  {
    ScheduleSpec bad;
    bad.id = "zero";
    bad.timezone = "UTC";
    bad.windows = {ScheduleWindow{600, 600}};
    const auto compiled = Schedule::compile(bad);
    ASSERT_FALSE(compiled.ok());
  }
  {
    ScheduleSpec bad;
    bad.id = "range";
    bad.timezone = "UTC";
    bad.windows = {ScheduleWindow{0, 1440}};
    const auto compiled = Schedule::compile(bad);
    ASSERT_FALSE(compiled.ok());
  }
}
