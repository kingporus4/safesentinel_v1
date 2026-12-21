#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sentinel::alert {

enum class ChannelType { telegram, webhook };

enum class AlertPurpose { alert, clip_ready, event_closed };

std::string_view to_string(AlertPurpose purpose) noexcept;
std::optional<AlertPurpose> parse_purpose(std::string_view text) noexcept;

// Severity ordering: low < medium < high < critical. Unknown -> -1.
int severity_rank(std::string_view severity) noexcept;
bool severity_at_least(std::string_view severity, std::string_view min_severity) noexcept;

// Plain HTTP request/response used by alert channels (TLS is handled by the
// platform client: WinHTTP on Windows, libcurl on POSIX).
struct HttpRequest {
  std::string method = "POST";
  std::string url;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;
  int timeout_ms = 10000;
};

struct HttpResponse {
  bool transport_ok = false;  // an HTTP response was received
  int status = 0;
  std::string body;
  std::optional<std::string> retry_after;  // Retry-After header value, if any
  std::string error;                       // transport error when !transport_ok
};

class IHttpClient {
 public:
  virtual ~IHttpClient() = default;
  IHttpClient(const IHttpClient&) = delete;
  IHttpClient& operator=(const IHttpClient&) = delete;

  virtual HttpResponse send(const HttpRequest& request) = 0;

 protected:
  IHttpClient() = default;
};

// Retry backoff sequence from Section 6.12, indexed by failed attempts so far
// (1-based): 1s, 5s, 30s, 2m, 10m, 30m, 30m, ...
std::int64_t retry_backoff_seconds(int failed_attempts) noexcept;

// Parses a Retry-After header value (delta seconds). Returns nullopt for
// absent, unparseable or non-positive values.
std::optional<std::int64_t> parse_retry_after_seconds(std::string_view value) noexcept;

}  // namespace sentinel::alert
