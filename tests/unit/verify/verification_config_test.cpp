#include "verify/verification_config.hpp"

#include <gtest/gtest.h>

#include <string>

#include <nlohmann/json.hpp>

namespace {

using nlohmann::json;
using sentinel::verify::parse_verification_config;
using sentinel::verify::VerificationConfig;
using sentinel::verify::VerificationMode;

TEST(VerificationConfigTest, DefaultsToOffWhenSectionMissing) {
  const auto parsed = parse_verification_config(json::object());
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  EXPECT_EQ(parsed.value().mode, VerificationMode::off);
  EXPECT_FALSE(parsed.value().enabled());
  EXPECT_EQ(parsed.value().max_wait_ms, 4000);
  EXPECT_EQ(parsed.value().max_per_camera_per_minute, 2);
  EXPECT_EQ(parsed.value().max_per_day, 100);
  EXPECT_EQ(parsed.value().min_severity, "high");
  EXPECT_DOUBLE_EQ(parsed.value().timeout_seconds, 10.0);
}

TEST(VerificationConfigTest, ResolvesEndpointAndApiKeyFromEnvironment) {
  const json document{{"verification",
                       json{{"mode", "gated"},
                            {"endpoint_url_env", "VLM_URL"},
                            {"api_key_env", "VLM_KEY"},
                            {"model", "qwen2.5-vl-3b"},
                            {"prompt_template", "Check {rule_name} ({rule})"},
                            {"timeout_seconds", 5.0},
                            {"max_wait_ms", 1500},
                            {"max_per_camera_per_minute", 3},
                            {"max_per_day", 50},
                            {"min_severity", "medium"}}}};
  const auto parsed = parse_verification_config(document, [](std::string_view name) {
    if (name == "VLM_URL") {
      return std::string("http://127.0.0.1:8080/v1/chat/completions");
    }
    if (name == "VLM_KEY") {
      return std::string("secret-key");
    }
    return std::string{};
  });
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const VerificationConfig& config = parsed.value();
  EXPECT_EQ(config.mode, VerificationMode::gated);
  EXPECT_TRUE(config.enabled());
  EXPECT_EQ(config.endpoint_url, "http://127.0.0.1:8080/v1/chat/completions");
  EXPECT_EQ(config.api_key, "secret-key");
  EXPECT_EQ(config.model, "qwen2.5-vl-3b");
  EXPECT_EQ(config.prompt_template, "Check {rule_name} ({rule})");
  EXPECT_DOUBLE_EQ(config.timeout_seconds, 5.0);
  EXPECT_EQ(config.max_wait_ms, 1500);
  EXPECT_EQ(config.max_per_camera_per_minute, 3);
  EXPECT_EQ(config.max_per_day, 50);
  EXPECT_EQ(config.min_severity, "medium");
}

TEST(VerificationConfigTest, AllowsEnabledModeWithoutEndpointForFailOpen) {
  const json document{{"verification", json{{"mode", "async"}}}};
  const auto parsed = parse_verification_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  EXPECT_EQ(parsed.value().mode, VerificationMode::async);
  EXPECT_TRUE(parsed.value().endpoint_url.empty());
}

TEST(VerificationConfigTest, RejectsInvalidValues) {
  const auto rejects = [](const json& verification) {
    const json document{{"verification", verification}};
    const auto parsed = parse_verification_config(document);
    EXPECT_FALSE(parsed.ok()) << "expected rejection for " << verification.dump();
  };
  rejects(json{{"mode", "always"}});
  rejects(json{{"mode", 1}});
  rejects(json{{"mode", "async"}, {"endpoint_url", "ftp://example"}});
  rejects(json{{"mode", "async"}, {"endpoint_url_env", 5}});
  rejects(json{{"mode", "async"}, {"model", ""}});
  rejects(json{{"mode", "async"}, {"prompt_template", ""}});
  rejects(json{{"mode", "async"}, {"timeout_seconds", 0.1}});
  rejects(json{{"mode", "async"}, {"timeout_seconds", 31}});
  rejects(json{{"mode", "async"}, {"max_wait_ms", 50}});
  rejects(json{{"mode", "async"}, {"max_per_camera_per_minute", -1}});
  rejects(json{{"mode", "async"}, {"max_per_day", 1000001}});
  rejects(json{{"mode", "async"}, {"min_severity", "urgent"}});
  EXPECT_FALSE(parse_verification_config(json::array()).ok());
}

}  // namespace
