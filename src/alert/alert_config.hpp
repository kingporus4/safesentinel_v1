#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "alert/alert_types.hpp"
#include "core/result.hpp"
#include "geom/schedule.hpp"

namespace sentinel::alert {

// One alert_channels entry from the site config (Section 6.12 / 7.2). Secrets
// referenced through *_env names are resolved with the provided env lookup;
// missing env values do not fail startup, they mark the channel unresolved so
// deliveries fail permanently with a clear error.
struct AlertChannelConfig {
  std::string id;
  ChannelType type = ChannelType::webhook;
  std::string min_severity = "low";
  bool notify_on_close = false;
  bool attach_snapshot = true;
  bool send_clip_followup = false;
  std::string quiet_hours_schedule;  // schedule id or empty
  int timeout_seconds = 10;
  int max_attempts = 8;
  std::string message_template;  // empty = built-in default
  bool resolved = true;
  std::string resolution_error;
  // Telegram
  std::string bot_token;
  std::string chat_id;
  // Webhook
  std::string url;
  std::string secret;
  std::map<std::string, std::string> headers;
  std::string public_base_url;
  bool include_snapshot_base64 = false;
};

// Per (camera, rule) notification binding: which channels receive events of
// the rule and the optional hourly flood-control cap.
struct RuleNotifyBinding {
  std::string camera_id;
  std::string rule_id;
  std::vector<std::string> channel_ids;
  int max_alerts_per_hour = 0;  // 0 = unlimited
};

struct AlertRuntimeConfig {
  std::string site_name;
  std::string site_timezone = "UTC";
  std::vector<AlertChannelConfig> channels;         // sorted by id
  std::map<std::string, geom::Schedule> schedules;  // quiet-hours schedules by id
  std::vector<RuleNotifyBinding> bindings;
  std::map<std::string, std::size_t> channel_index;
  std::map<std::string, std::size_t> binding_index;  // "camera_id|rule_id"

  [[nodiscard]] const AlertChannelConfig* find_channel(std::string_view id) const noexcept;
  [[nodiscard]] const RuleNotifyBinding* find_binding(std::string_view camera_id,
                                                      std::string_view rule_id) const noexcept;
};

// Extracts alert_channels, quiet-hours schedules and per-rule notify bindings
// from a schema + semantic valid site configuration. `env_lookup` defaults to
// the process environment.
core::Result<AlertRuntimeConfig> parse_alert_runtime_config(
    const nlohmann::json& document,
    const std::function<std::string(std::string_view)>& env_lookup = {});

}  // namespace sentinel::alert
