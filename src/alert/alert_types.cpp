#include "alert/alert_types.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>

namespace sentinel::alert {

std::string_view to_string(AlertPurpose purpose) noexcept {
  switch (purpose) {
    case AlertPurpose::alert:
      return "alert";
    case AlertPurpose::clip_ready:
      return "clip_ready";
    case AlertPurpose::event_closed:
      return "event_closed";
  }
  return "alert";
}

std::optional<AlertPurpose> parse_purpose(std::string_view text) noexcept {
  if (text == "alert") {
    return AlertPurpose::alert;
  }
  if (text == "clip_ready") {
    return AlertPurpose::clip_ready;
  }
  if (text == "event_closed") {
    return AlertPurpose::event_closed;
  }
  return std::nullopt;
}

int severity_rank(std::string_view severity) noexcept {
  if (severity == "low") {
    return 0;
  }
  if (severity == "medium") {
    return 1;
  }
  if (severity == "high") {
    return 2;
  }
  if (severity == "critical") {
    return 3;
  }
  return -1;
}

bool severity_at_least(std::string_view severity, std::string_view min_severity) noexcept {
  const int min_rank = severity_rank(min_severity);
  if (min_rank < 0) {
    return true;
  }
  return severity_rank(severity) >= min_rank;
}

std::int64_t retry_backoff_seconds(int failed_attempts) noexcept {
  constexpr std::array<std::int64_t, 6> kBackoff{1, 5, 30, 120, 600, 1800};
  if (failed_attempts <= 0) {
    return kBackoff.front();
  }
  const std::size_t index =
      std::min(static_cast<std::size_t>(failed_attempts - 1), kBackoff.size() - 1);
  return kBackoff[index];
}

std::optional<std::int64_t> parse_retry_after_seconds(std::string_view value) noexcept {
  // Trim leading/trailing whitespace.
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' ||
                            value.back() == '\n')) {
    value.remove_suffix(1);
  }
  if (value.empty()) {
    return std::nullopt;
  }
  std::int64_t seconds = 0;
  const char* begin = value.data();
  const char* end = value.data() + value.size();
  const auto parsed = std::from_chars(begin, end, seconds);
  if (parsed.ec != std::errc{} || parsed.ptr != end || seconds <= 0) {
    return std::nullopt;
  }
  return seconds;
}

}  // namespace sentinel::alert
