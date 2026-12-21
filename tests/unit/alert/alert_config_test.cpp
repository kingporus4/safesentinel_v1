#include "alert/alert_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"
#include "core/time.hpp"

using nlohmann::json;
using sentinel::alert::AlertRuntimeConfig;
using sentinel::alert::ChannelType;
using sentinel::alert::parse_alert_runtime_config;
using sentinel::core::ErrorCode;

namespace {

json load_example() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  auto loaded = sentinel::core::config::load_and_validate(path);
  if (!loaded) {
    ADD_FAILURE() << "example config invalid: " << loaded.error().describe();
    return json::object();
  }
  return loaded.value();
}

std::function<std::string(std::string_view)> env_from(std::map<std::string, std::string> values) {
  return [values = std::move(values)](std::string_view name) {
    const auto it = values.find(std::string(name));
    return it == values.end() ? std::string{} : it->second;
  };
}

}  // namespace

TEST(AlertConfigTest, ParsesExampleChannelsBindingsAndSchedules) {
  const auto parsed = parse_alert_runtime_config(
      load_example(),
      env_from({{"SAFE_SENTINEL_TELEGRAM_BOT_TOKEN", "123456:TEST-TOKEN"},
                {"SAFE_SENTINEL_TELEGRAM_CHAT_ID", "-100998877"},
                {"SAFE_SENTINEL_ERP_WEBHOOK_URL", "https://erp.example.test/hooks/sentinel"},
                {"SAFE_SENTINEL_ERP_WEBHOOK_SECRET", "s3cret-key"}}));
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const AlertRuntimeConfig& config = parsed.value();
  EXPECT_EQ(config.site_name, "North Logistics Yard");
  EXPECT_EQ(config.site_timezone, "Asia/Kolkata");

  // Channels are sorted by id: telegram_security, webhook_erp.
  ASSERT_EQ(config.channels.size(), 2U);
  const auto* telegram = config.find_channel("telegram_security");
  ASSERT_NE(telegram, nullptr);
  EXPECT_EQ(telegram->type, ChannelType::telegram);
  EXPECT_EQ(telegram->bot_token, "123456:TEST-TOKEN");
  EXPECT_EQ(telegram->chat_id, "-100998877");
  EXPECT_EQ(telegram->min_severity, "medium");
  EXPECT_TRUE(telegram->attach_snapshot);
  EXPECT_FALSE(telegram->send_clip_followup);
  EXPECT_FALSE(telegram->notify_on_close);
  EXPECT_EQ(telegram->timeout_seconds, 10);
  EXPECT_EQ(telegram->max_attempts, 8);
  EXPECT_TRUE(telegram->quiet_hours_schedule.empty());
  EXPECT_TRUE(telegram->resolved);

  const auto* webhook = config.find_channel("webhook_erp");
  ASSERT_NE(webhook, nullptr);
  EXPECT_EQ(webhook->type, ChannelType::webhook);
  EXPECT_EQ(webhook->url, "https://erp.example.test/hooks/sentinel");
  EXPECT_EQ(webhook->secret, "s3cret-key");
  EXPECT_EQ(webhook->min_severity, "high");
  EXPECT_TRUE(webhook->attach_snapshot);
  EXPECT_FALSE(webhook->include_snapshot_base64);
  EXPECT_EQ(webhook->timeout_seconds, 5);
  EXPECT_EQ(webhook->max_attempts, 8);
  EXPECT_TRUE(webhook->resolved);

  // Schedules compiled for quiet hours.
  ASSERT_EQ(config.schedules.count("night_22_0530"), 1U);
  const auto& night = config.schedules.at("night_22_0530");
  // 23:30 IST (18:00 UTC) is inside 22:00-05:30 IST; 15:30 IST is not.
  const auto inside = sentinel::core::parse_utc_ms("2027-01-05T18:00:00.000Z");
  const auto outside = sentinel::core::parse_utc_ms("2027-01-05T10:00:00.000Z");
  ASSERT_TRUE(inside.ok() && outside.ok());
  EXPECT_TRUE(night.active_at(inside.value()));
  EXPECT_FALSE(night.active_at(outside.value()));

  // Rule notify bindings.
  const auto* after_hours = config.find_binding("yard_cam_04", "r_after_hours_bay2");
  ASSERT_NE(after_hours, nullptr);
  EXPECT_EQ(after_hours->channel_ids,
            (std::vector<std::string>{"telegram_security", "webhook_erp"}));
  EXPECT_EQ(after_hours->max_alerts_per_hour, 0);
  const auto* idling = config.find_binding("yard_cam_04", "r_truck_idling_bay2");
  ASSERT_NE(idling, nullptr);
  EXPECT_EQ(idling->channel_ids, (std::vector<std::string>{"telegram_security"}));
  EXPECT_EQ(config.find_binding("yard_cam_04", "missing_rule"), nullptr);
  EXPECT_EQ(config.find_binding("missing_camera", "r_after_hours_bay2"), nullptr);
}

TEST(AlertConfigTest, MissingEnvMarksChannelUnresolvedWithoutFailingParse) {
  const auto parsed = parse_alert_runtime_config(load_example(), env_from({}));
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto* telegram = parsed.value().find_channel("telegram_security");
  ASSERT_NE(telegram, nullptr);
  EXPECT_FALSE(telegram->resolved);
  EXPECT_NE(telegram->resolution_error.find("SAFE_SENTINEL_TELEGRAM_BOT_TOKEN"),
            std::string::npos);
  const auto* webhook = parsed.value().find_channel("webhook_erp");
  ASSERT_NE(webhook, nullptr);
  EXPECT_FALSE(webhook->resolved);
  EXPECT_NE(webhook->resolution_error.find("SAFE_SENTINEL_ERP_WEBHOOK_URL"), std::string::npos);
}

TEST(AlertConfigTest, LiteralSecretsIntegerChatIdAndQuietHoursSchedule) {
  json document;
  document["site"] = {{"name", "Site"}, {"timezone", "UTC"}};
  document["schedules"] = json::array({json{
      {"id", "quiet_night"},
      {"timezone", "UTC"},
      {"days", json::array({"mon", "tue", "wed", "thu", "fri", "sat", "sun"})},
      {"windows", json::array({json{{"start", "22:00"}, {"end", "06:00"}}})}}});
  document["alert_channels"] = {
      {"tg_literal",
       {{"type", "telegram"},
        {"bot_token_secret", "999:LITERAL"},
        {"chat_id", -1001234567890LL},
        {"quiet_hours_schedule", "quiet_night"},
        {"notify_on_close", true},
        {"send_clip_followup", true},
        {"attach_snapshot", false},
        {"template", "Custom {rule} {event_id}"},
        {"max_attempts", 3}}},
      {"hook_literal",
       {{"type", "webhook"},
        {"url", "http://127.0.0.1:9000/hook"},
        {"secret", "abc"},
        {"headers", {{"X-Token", "v1"}}},
        {"public_base_url", "https://public.example.test/"}}}};
  document["cameras"] = json::array({json{
      {"id", "cam_a"},
      {"rules", json::array({json{{"id", "r1"},
                                  {"notify", json::array({"tg_literal", "hook_literal"})},
                                  {"max_alerts_per_hour", 5}}})}}});

  const auto parsed = parse_alert_runtime_config(document, env_from({}));
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto* telegram = parsed.value().find_channel("tg_literal");
  ASSERT_NE(telegram, nullptr);
  EXPECT_TRUE(telegram->resolved);
  EXPECT_EQ(telegram->bot_token, "999:LITERAL");
  EXPECT_EQ(telegram->chat_id, "-1001234567890");
  EXPECT_EQ(telegram->quiet_hours_schedule, "quiet_night");
  EXPECT_TRUE(telegram->notify_on_close);
  EXPECT_TRUE(telegram->send_clip_followup);
  EXPECT_FALSE(telegram->attach_snapshot);
  EXPECT_EQ(telegram->message_template, "Custom {rule} {event_id}");
  EXPECT_EQ(telegram->max_attempts, 3);
  EXPECT_EQ(parsed.value().schedules.count("quiet_night"), 1U);

  const auto* webhook = parsed.value().find_channel("hook_literal");
  ASSERT_NE(webhook, nullptr);
  EXPECT_TRUE(webhook->resolved);
  EXPECT_EQ(webhook->url, "http://127.0.0.1:9000/hook");
  EXPECT_EQ(webhook->secret, "abc");
  EXPECT_EQ(webhook->public_base_url, "https://public.example.test");
  EXPECT_EQ(webhook->headers.at("X-Token"), "v1");
  EXPECT_TRUE(webhook->attach_snapshot);  // default
  EXPECT_EQ(webhook->min_severity, "low");  // default

  const auto* binding = parsed.value().find_binding("cam_a", "r1");
  ASSERT_NE(binding, nullptr);
  EXPECT_EQ(binding->channel_ids, (std::vector<std::string>{"tg_literal", "hook_literal"}));
  EXPECT_EQ(binding->max_alerts_per_hour, 5);
}

TEST(AlertConfigTest, RejectsUnknownQuietHoursScheduleAndMalformedDocuments) {
  json document;
  document["site"] = {{"name", "Site"}, {"timezone", "UTC"}};
  document["schedules"] = json::array();
  document["alert_channels"] = {
      {"tg",
       {{"type", "telegram"},
        {"bot_token_secret", "t"},
        {"chat_id", "1"},
        {"quiet_hours_schedule", "does_not_exist"}}}};
  document["cameras"] = json::array();
  const auto result = parse_alert_runtime_config(document, env_from({}));
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::invalid_argument);

  EXPECT_EQ(parse_alert_runtime_config(json::array(), env_from({})).error().code,
            ErrorCode::invalid_argument);
}
