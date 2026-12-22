#include "verify/verification_config.hpp"

#include <cmath>
#include <utility>

#include "alert/alert_types.hpp"

namespace sentinel::verify {
namespace {

using core::Error;
using core::ErrorCode;
using nlohmann::json;

Error config_error(std::string message) {
  return Error{ErrorCode::invalid_argument, std::move(message), "verification_config"};
}

bool read_string(const json& object, const char* key, std::string& target, bool allow_empty,
                 std::size_t max_length, std::string& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_string()) {
    error = std::string("verification.") + key + " must be a string";
    return false;
  }
  const std::string value = it->get<std::string>();
  if (!allow_empty && value.empty()) {
    error = std::string("verification.") + key + " must not be empty";
    return false;
  }
  if (value.size() > max_length) {
    error = std::string("verification.") + key + " is too long";
    return false;
  }
  target = value;
  return true;
}

bool read_int(const json& object, const char* key, int& target, int minimum, int maximum,
              std::string& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_number_integer()) {
    error = std::string("verification.") + key + " must be an integer";
    return false;
  }
  const int value = it->get<int>();
  if (value < minimum || value > maximum) {
    error = std::string("verification.") + key + " is out of range";
    return false;
  }
  target = value;
  return true;
}

bool read_number(const json& object, const char* key, double& target, double minimum,
                 double maximum, std::string& error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    return true;
  }
  if (!it->is_number()) {
    error = std::string("verification.") + key + " must be a number";
    return false;
  }
  const double value = it->get<double>();
  if (!std::isfinite(value) || value < minimum || value > maximum) {
    error = std::string("verification.") + key + " is out of range";
    return false;
  }
  target = value;
  return true;
}

bool looks_like_http_url(std::string_view url) {
  return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

}  // namespace

std::string_view to_string(VerificationMode mode) noexcept {
  switch (mode) {
    case VerificationMode::off: return "off";
    case VerificationMode::async: return "async";
    case VerificationMode::gated: return "gated";
  }
  return "off";
}

std::optional<VerificationMode> parse_verification_mode(std::string_view text) {
  if (text == "off") {
    return VerificationMode::off;
  }
  if (text == "async") {
    return VerificationMode::async;
  }
  if (text == "gated") {
    return VerificationMode::gated;
  }
  return std::nullopt;
}

core::Result<VerificationConfig> parse_verification_config(
    const nlohmann::json& document,
    const std::function<std::string(std::string_view)>& env_lookup) {
  if (!document.is_object()) {
    return config_error("site config must be a JSON object");
  }
  VerificationConfig config;
  const auto section_it = document.find("verification");
  if (section_it == document.end()) {
    return config;
  }
  if (!section_it->is_object()) {
    return config_error("verification must be an object");
  }
  const json& section = *section_it;
  std::string error;

  if (section.contains("mode")) {
    if (!section.at("mode").is_string()) {
      return config_error("verification.mode must be a string");
    }
    const auto parsed = parse_verification_mode(section.at("mode").get<std::string>());
    if (!parsed.has_value()) {
      return config_error("verification.mode must be 'off', 'async' or 'gated'");
    }
    config.mode = *parsed;
  }

  std::string endpoint_url;
  std::string endpoint_url_env;
  std::string api_key_env;
  if (!read_string(section, "endpoint_url", endpoint_url, true, 2048, error) ||
      !read_string(section, "endpoint_url_env", endpoint_url_env, true, 128, error) ||
      !read_string(section, "api_key_env", api_key_env, true, 128, error) ||
      !read_string(section, "model", config.model, false, 128, error) ||
      !read_string(section, "prompt_template", config.prompt_template, false, 2000, error) ||
      !read_string(section, "min_severity", config.min_severity, false, 32, error) ||
      !read_number(section, "timeout_seconds", config.timeout_seconds, 0.5, 30.0, error) ||
      !read_int(section, "max_wait_ms", config.max_wait_ms, 100, 30000, error) ||
      !read_int(section, "max_per_camera_per_minute", config.max_per_camera_per_minute, 0, 600,
                error) ||
      !read_int(section, "max_per_day", config.max_per_day, 0, 1000000, error)) {
    return config_error(error);
  }
  if (!endpoint_url.empty() && !looks_like_http_url(endpoint_url)) {
    return config_error("verification.endpoint_url must start with http:// or https://");
  }
  if (alert::severity_rank(config.min_severity) < 0) {
    return config_error("verification.min_severity must be low, medium, high or critical");
  }

  const auto lookup = [&env_lookup](const std::string& name) {
    if (name.empty() || !env_lookup) {
      return std::string{};
    }
    return env_lookup(name);
  };
  config.endpoint_url = !endpoint_url.empty() ? endpoint_url : lookup(endpoint_url_env);
  if (!config.endpoint_url.empty() && !looks_like_http_url(config.endpoint_url)) {
    return config_error("resolved verification endpoint URL must start with http:// or https://");
  }
  config.api_key = lookup(api_key_env);
  return config;
}

}  // namespace sentinel::verify
