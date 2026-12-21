#include "core/time.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace sentinel::core {
namespace {

TEST(TimeTest, FormatsEpochAndKnownInstants) {
  EXPECT_EQ(format_utc_ms(0), "1970-01-01T00:00:00.000Z");
  EXPECT_EQ(format_utc_ms(1000), "1970-01-01T00:00:01.000Z");
  EXPECT_EQ(format_utc_ms(86'400'000), "1970-01-02T00:00:00.000Z");
  EXPECT_EQ(format_utc_ms(-1), "1969-12-31T23:59:59.999Z");
  EXPECT_EQ(format_utc_ms(-86'400'001), "1969-12-30T23:59:59.999Z");
}

TEST(TimeTest, FormatsWithOffsets) {
  EXPECT_EQ(format_with_offset_ms(0, 0), "1970-01-01T00:00:00.000+00:00");
  EXPECT_EQ(format_with_offset_ms(0, 330), "1970-01-01T05:30:00.000+05:30");
  EXPECT_EQ(format_with_offset_ms(0, -480), "1969-12-31T16:00:00.000-08:00");
  EXPECT_EQ(format_with_offset_ms(0, 345), "1970-01-01T05:45:00.000+05:45");

  auto utc = parse_utc_ms("2026-12-20T21:14:03.212Z");
  ASSERT_TRUE(utc.ok());
  EXPECT_EQ(format_with_offset_ms(utc.value(), 330), "2026-12-21T02:44:03.212+05:30");
  EXPECT_EQ(format_with_offset_ms(utc.value(), -300), "2026-12-20T16:14:03.212-05:00");
}

TEST(TimeTest, ParseRoundTripsFormatting) {
  constexpr const char* kTimestamps[] = {
      "1970-01-01T00:00:00.000Z",
      "2000-02-29T12:34:56.789Z",
      "2026-12-20T21:14:03.212Z",
      "2028-02-29T23:59:59.999Z",
      "9999-12-31T23:59:59.999Z",
  };
  for (const char* text : kTimestamps) {
    auto parsed = parse_utc_ms(text);
    ASSERT_TRUE(parsed.ok()) << text;
    EXPECT_EQ(format_utc_ms(parsed.value()), text);
  }
}

TEST(TimeTest, ParsesVariableFractionDigits) {
  auto whole = parse_utc_ms("1970-01-01T00:00:01Z");
  ASSERT_TRUE(whole.ok());
  EXPECT_EQ(whole.value(), 1000);

  auto tenths = parse_utc_ms("1970-01-01T00:00:01.2Z");
  ASSERT_TRUE(tenths.ok());
  EXPECT_EQ(tenths.value(), 1200);

  auto hundredths = parse_utc_ms("1970-01-01T00:00:01.02Z");
  ASSERT_TRUE(hundredths.ok());
  EXPECT_EQ(hundredths.value(), 1020);

  auto millis = parse_utc_ms("1970-01-01T00:00:01.002Z");
  ASSERT_TRUE(millis.ok());
  EXPECT_EQ(millis.value(), 1002);
}

TEST(TimeTest, RejectsMalformedTimestamps) {
  constexpr const char* kInvalid[] = {
      "",
      "not-a-timestamp",
      "2026-12-20 21:14:03.212Z",
      "2026-12-20T21:14:03.212",              // missing Z
      "2026-12-20T21:14:03.212+05:30",        // non-UTC offset
      "2026-12-20T21:14:03.212z",             // lowercase z
      "2026-12-20T21:14:03.212Ztrailing",     // trailing junk
      "2026-12-20T21:14:03.1234Z",            // too many fractional digits
      "2026-12-20T21:14:03.Z",                // empty fraction
      "2026-12-20T24:00:00Z",                 // hour out of range
      "2026-12-20T21:60:00Z",                 // minute out of range
      "2026-12-20T21:14:60Z",                 // leap second rejected
      "2027-02-29T00:00:00Z",                 // not a leap year
      "2026-13-01T00:00:00Z",                 // month out of range
      "2026-00-01T00:00:00Z",                 // month out of range
      "2026-12-00T00:00:00Z",                 // day out of range
      "2026-12-32T00:00:00Z",                 // day out of range
      "1969-12-31T23:59:59.000Z",             // before 1970
      "2026/12/20T21:14:03.212Z",             // wrong separators
      "abcd-ef-ghTij:kl:mn.opsZ",             // letters
  };
  for (const char* text : kInvalid) {
    auto parsed = parse_utc_ms(text);
    EXPECT_FALSE(parsed.ok()) << text;
    if (!parsed.ok()) {
      EXPECT_EQ(parsed.error().code, ErrorCode::parse_error) << text;
    }
  }
}

TEST(TimeTest, LeapDayHandling) {
  auto valid = parse_utc_ms("2028-02-29T00:00:00Z");
  EXPECT_TRUE(valid.ok());
  EXPECT_EQ(format_utc_ms(valid.value()), "2028-02-29T00:00:00.000Z");

  EXPECT_FALSE(parse_utc_ms("2100-02-29T00:00:00Z").ok());
  EXPECT_TRUE(parse_utc_ms("2000-02-29T00:00:00Z").ok());
  EXPECT_FALSE(parse_utc_ms("2026-02-29T00:00:00Z").ok());
}

TEST(TimeTest, DateValidation) {
  EXPECT_TRUE(is_valid_date(2028, 2, 29));
  EXPECT_FALSE(is_valid_date(2027, 2, 29));
  EXPECT_TRUE(is_valid_date(2000, 2, 29));
  EXPECT_FALSE(is_valid_date(1900, 2, 29));
  EXPECT_TRUE(is_valid_date(2026, 12, 31));
  EXPECT_FALSE(is_valid_date(2026, 13, 1));
  EXPECT_FALSE(is_valid_date(2026, 0, 1));
  EXPECT_FALSE(is_valid_date(2026, 4, 31));
  EXPECT_FALSE(is_valid_date(2026, 1, 0));
}

TEST(TimeTest, ClocksAdvance) {
  const UtcMs wall_before = utc_now_ms();
  const MonoMs mono_before = mono_now_ms();
  const auto system_now = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
  const UtcMs wall_after = utc_now_ms();
  const MonoMs mono_after = mono_now_ms();

  EXPECT_GE(wall_after, wall_before);
  EXPECT_GE(mono_after, mono_before);
  EXPECT_GT(wall_before, 1'700'000'000'000LL);  // after Nov 2023
  EXPECT_LE(std::llabs(wall_before - system_now), 5000);  // wall clock == system clock
}

}  // namespace
}  // namespace sentinel::core
