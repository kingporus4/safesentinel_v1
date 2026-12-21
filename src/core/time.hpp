#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "core/result.hpp"

namespace sentinel::core {

// Milliseconds since the Unix epoch (UTC). Wall-clock timestamps are used for
// event times and storage; never for durations.
using UtcMs = std::int64_t;
// Monotonically increasing milliseconds from an arbitrary origin. Used for
// durations, timeouts, FPS pacing, and staleness checks.
using MonoMs = std::int64_t;

UtcMs utc_now_ms();
MonoMs mono_now_ms();

// ISO-8601 UTC with millisecond precision: "2026-12-20T21:14:03.212Z".
std::string format_utc_ms(UtcMs utc_ms);

// ISO-8601 with explicit offset (minutes east of UTC), e.g. offset=330 yields
// "2026-12-21T02:44:03.212+05:30". Offset 0 yields "+00:00".
std::string format_with_offset_ms(UtcMs utc_ms, int offset_minutes);

// Strict parser for UTC ISO-8601 timestamps: "YYYY-MM-DDTHH:MM:SS[.fff]Z".
// Fractional seconds accept 1-3 digits. Rejects invalid dates, non-UTC
// offsets, leap seconds, and trailing characters.
Result<UtcMs> parse_utc_ms(std::string_view text);

// Proleptic Gregorian calendar validation (leap years included).
bool is_valid_date(int year, int month, int day);

// True when `name` is a valid IANA timezone id known to the C++20 chrono tz
// database (e.g. "Asia/Kolkata", "Europe/Berlin", "UTC").
bool is_valid_iana_timezone(std::string_view name);

// UTC offset in minutes east of UTC for an IANA timezone at a given instant
// (accounts for daylight saving transitions). Error code invalid_argument for
// unknown timezone names.
Result<int> utc_offset_minutes_at(UtcMs utc_ms, std::string_view timezone);

// ISO-8601 site-local timestamp with explicit offset, e.g.
// "2026-12-21T02:44:03.212+05:30" (Asia/Kolkata).
Result<std::string> format_local_ms(UtcMs utc_ms, std::string_view timezone);

// Site-local calendar date path "YYYY/MM/DD" used for evidence storage
// directories (Section 7.1).
Result<std::string> local_date_path(UtcMs utc_ms, std::string_view timezone);

}  // namespace sentinel::core
