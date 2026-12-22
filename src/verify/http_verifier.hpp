#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "alert/alert_types.hpp"
#include "verify/verifier.hpp"

namespace sentinel::verify {

struct OpenAiVerifierOptions {
  std::string endpoint_url;  // full OpenAI-compatible chat completions URL
  std::string api_key;
  std::string model = "vlm";
  std::string prompt_template;
  int timeout_ms = 10000;
  // Injectable HTTP transport for tests; null creates the platform client.
  std::unique_ptr<alert::IHttpClient> http_client;
};

// Optional HTTP client for an operator-configured OpenAI-compatible/local VLM
// endpoint (Section 6.10). Sends the event snapshot JPEG + prompt only (no
// clip). Every failure path returns verdict=unsure so callers fail open.
class OpenAiCompatibleVerifier final : public IVerifier {
 public:
  explicit OpenAiCompatibleVerifier(OpenAiVerifierOptions options);

  VerificationResult verify(const VerificationRequest& request) override;

  // Same as verify() with an explicit timeout (used by gated mode to bound
  // the wait to max_wait_ms).
  VerificationResult verify_with_timeout(const VerificationRequest& request, int timeout_ms);

  // Parses an OpenAI chat-completions body into a VerificationResult.
  static VerificationResult parse_response_body(std::string_view body);

  // Replaces {rule_name} / {rule} placeholders in the configured template.
  static std::string render_prompt(std::string_view prompt_template,
                                   std::string_view rule_name);

 private:
  OpenAiVerifierOptions options_;
  std::unique_ptr<alert::IHttpClient> http_client_;
};

}  // namespace sentinel::verify
