#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "core/result.hpp"

namespace sentinel::verify {

enum class VerificationMode { off, async, gated };

std::string_view to_string(VerificationMode mode) noexcept;
std::optional<VerificationMode> parse_verification_mode(std::string_view text);

// Optional VLM verification hook settings (Section 6.10). Disabled by
// default; no VLM is bundled — the operator points `endpoint_url` or
// `endpoint_url_env` at an OpenAI-compatible/local chat-completions endpoint.
struct VerificationConfig {
  VerificationMode mode = VerificationMode::off;
  std::string endpoint_url;  // resolved from endpoint_url / endpoint_url_env
  std::string api_key;       // resolved from api_key_env (never serialized)
  std::string model = "vlm";
  std::string prompt_template =
      "CCTV alert '{rule_name}'. Does this snapshot show a real security concern? "
      "Reply with JSON only: {\"verdict\":\"confirm|reject|unsure\","
      "\"reason\":\"short explanation\",\"confidence\":0.0}";
  double timeout_seconds = 10.0;
  int max_wait_ms = 4000;
  int max_per_camera_per_minute = 2;
  int max_per_day = 100;
  std::string min_severity = "high";

  [[nodiscard]] bool enabled() const noexcept { return mode != VerificationMode::off; }
};

core::Result<VerificationConfig> parse_verification_config(
    const nlohmann::json& document,
    const std::function<std::string(std::string_view)>& env_lookup = {});

}  // namespace sentinel::verify
