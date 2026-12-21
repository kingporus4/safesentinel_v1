#pragma once

#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace sentinel::core::redact {

inline constexpr std::string_view kMarker = "***REDACTED***";

// True for JSON keys whose values must never be logged or exported
// (password, secret, token, api_key, ...). Environment-variable reference keys
// such as "url_env", "bot_token_env", or "secret_env" hold names, not secret
// values, and are not treated as sensitive.
bool is_sensitive_key(std::string_view key);

// Redacts secrets embedded in free text: credentials in URLs
// ("rtsp://user:pass@host" -> "rtsp://***REDACTED***@host"), Telegram bot tokens
// ("bot123:ABC..." -> "***REDACTED***"), and key=value / key: value pairs whose
// key is sensitive.
std::string text(std::string_view input);

// Recursively redacts sensitive object keys and sensitive string values.
void json_in_place(nlohmann::json& value);

nlohmann::json json_copy(const nlohmann::json& value);

}  // namespace sentinel::core::redact
