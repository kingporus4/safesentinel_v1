#include "verify/http_verifier.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "alert/http_client.hpp"

namespace sentinel::verify {
namespace {

using nlohmann::json;

std::string base64_encode(std::string_view bytes) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((bytes.size() + 2U) / 3U) * 4U);
  for (std::size_t i = 0; i < bytes.size(); i += 3U) {
    const std::uint32_t b0 = static_cast<unsigned char>(bytes[i]);
    const std::uint32_t b1 =
        i + 1U < bytes.size() ? static_cast<unsigned char>(bytes[i + 1U]) : 0U;
    const std::uint32_t b2 =
        i + 2U < bytes.size() ? static_cast<unsigned char>(bytes[i + 2U]) : 0U;
    const std::uint32_t triple = (b0 << 16U) | (b1 << 8U) | b2;
    out.push_back(kTable[(triple >> 18U) & 0x3FU]);
    out.push_back(kTable[(triple >> 12U) & 0x3FU]);
    out.push_back(i + 1U < bytes.size() ? kTable[(triple >> 6U) & 0x3FU] : '=');
    out.push_back(i + 2U < bytes.size() ? kTable[triple & 0x3FU] : '=');
  }
  return out;
}

std::string lower_ascii(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return text;
}

std::string truncate_text(std::string text, std::size_t max_length) {
  if (text.size() > max_length) {
    text.resize(max_length);
  }
  return text;
}

std::optional<Verdict> verdict_from_text(std::string text) {
  text = lower_ascii(std::move(text));
  if (text == "confirm" || text == "confirmed") {
    return Verdict::confirm;
  }
  if (text == "reject" || text == "rejected") {
    return Verdict::reject;
  }
  if (text == "unsure" || text == "unverified" || text == "uncertain") {
    return Verdict::unsure;
  }
  return std::nullopt;
}

std::string replace_all(std::string text, std::string_view needle, std::string_view replacement) {
  if (needle.empty()) {
    return text;
  }
  std::size_t position = 0;
  while ((position = text.find(needle, position)) != std::string::npos) {
    text.replace(position, needle.size(), replacement);
    position += replacement.size();
  }
  return text;
}

}  // namespace

std::string OpenAiCompatibleVerifier::render_prompt(std::string_view prompt_template,
                                                     std::string_view rule_name) {
  std::string prompt(prompt_template);
  prompt = replace_all(std::move(prompt), "{rule_name}", rule_name);
  prompt = replace_all(std::move(prompt), "{rule}", rule_name);
  return prompt;
}

OpenAiCompatibleVerifier::OpenAiCompatibleVerifier(OpenAiVerifierOptions options)
    : options_(std::move(options)) {
  http_client_ = std::move(options_.http_client);
  if (!http_client_) {
    http_client_ = alert::create_http_client();
  }
}

VerificationResult OpenAiCompatibleVerifier::verify(const VerificationRequest& request) {
  return verify_with_timeout(request, options_.timeout_ms);
}

VerificationResult OpenAiCompatibleVerifier::verify_with_timeout(
    const VerificationRequest& request, int timeout_ms) {
  VerificationResult result;
  result.verdict = Verdict::unsure;
  if (options_.endpoint_url.empty()) {
    result.reason = "verification endpoint is not configured";
    return result;
  }
  if (!http_client_) {
    result.reason = "HTTP client is not available";
    return result;
  }
  if (request.snapshot_jpeg.empty()) {
    result.reason = "event snapshot is unavailable";
    return result;
  }
  const std::string prompt =
      request.prompt.empty()
          ? render_prompt(options_.prompt_template, request.rule_name)
          : request.prompt;
  json payload;
  payload["model"] = options_.model;
  payload["messages"] = json::array({json{
      {"role", "user"},
      {"content",
       json::array({json{{"type", "text"}, {"text", prompt}},
                    json{{"type", "image_url"},
                         {"image_url",
                          json{{"url", "data:image/jpeg;base64," +
                                            base64_encode(request.snapshot_jpeg)}}}}})}}});
  payload["temperature"] = 0;
  payload["max_tokens"] = 200;

  alert::HttpRequest http;
  http.method = "POST";
  http.url = options_.endpoint_url;
  http.timeout_ms = std::max(100, timeout_ms);
  http.headers.emplace_back("Content-Type", "application/json");
  if (!options_.api_key.empty()) {
    http.headers.emplace_back("Authorization", "Bearer " + options_.api_key);
  }
  http.body = payload.dump();

  try {
    const alert::HttpResponse response = http_client_->send(http);
    if (!response.transport_ok) {
      result.reason =
          "verification request failed: " +
          truncate_text(response.error.empty() ? std::string("transport error") : response.error,
                        200);
      return result;
    }
    if (response.status < 200 || response.status >= 300) {
      result.reason =
          "verification endpoint returned HTTP " + std::to_string(response.status);
      return result;
    }
    return parse_response_body(response.body);
  } catch (const std::exception& error) {
    result.reason = std::string("verification error: ") + truncate_text(error.what(), 200);
    return result;
  }
}

VerificationResult OpenAiCompatibleVerifier::parse_response_body(std::string_view body) {
  VerificationResult result;
  result.verdict = Verdict::unsure;
  try {
    const json parsed = json::parse(body.begin(), body.end());
    std::string content;
    if (parsed.is_object()) {
      const auto choices = parsed.find("choices");
      if (choices != parsed.end() && choices->is_array() && !choices->empty()) {
        const json& first = choices->at(0);
        if (first.is_object() && first.contains("message") && first.at("message").is_object()) {
          const json& message = first.at("message");
          if (message.contains("content") && message.at("content").is_string()) {
            content = message.at("content").get<std::string>();
          }
        }
      }
    }
    if (content.empty()) {
      result.reason = "verification response had no message content";
      return result;
    }
    const std::size_t open = content.find('{');
    const std::size_t close = content.rfind('}');
    if (open != std::string::npos && close != std::string::npos && close > open) {
      try {
        const json inner = json::parse(content.substr(open, close - open + 1));
        if (inner.is_object() && inner.contains("verdict") && inner.at("verdict").is_string()) {
          const auto verdict = verdict_from_text(inner.at("verdict").get<std::string>());
          if (verdict.has_value()) {
            result.verdict = *verdict;
          }
        }
        if (inner.is_object() && inner.contains("reason") && inner.at("reason").is_string()) {
          result.reason = truncate_text(inner.at("reason").get<std::string>(), 300);
        }
        if (inner.is_object() && inner.contains("confidence") &&
            inner.at("confidence").is_number()) {
          result.confidence =
              std::clamp(inner.at("confidence").get<double>(), 0.0, 1.0);
        }
        if (result.verdict == Verdict::unsure && result.reason.empty()) {
          result.reason = truncate_text(content, 200);
        }
        return result;
      } catch (const std::exception&) {
        // Fall through to keyword classification.
      }
    }
    const std::string lower = lower_ascii(content);
    if (lower.find("reject") != std::string::npos) {
      result.verdict = Verdict::reject;
    } else if (lower.find("confirm") != std::string::npos) {
      result.verdict = Verdict::confirm;
    } else {
      result.verdict = Verdict::unsure;
    }
    result.reason = truncate_text(content, 200);
  } catch (const std::exception&) {
    result.verdict = Verdict::unsure;
    result.reason = "invalid verification response";
  }
  return result;
}

}  // namespace sentinel::verify
