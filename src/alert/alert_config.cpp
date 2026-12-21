#include "alert/alert_config.hpp"

#include <array>
#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "core/env.hpp"

namespace sentinel::alert {
namespace {

using core::Error;
using core::ErrorCode;
using nlohmann::json;

const json* find_object(const json& object, const char* key) {
  const auto it = object.find(key);
  if (it == object.end() || !it->is_object()) {
    return nullptr;
  }
  return &*it;
}

std::string string_or(const json& object, const char* key, std::string fallback = {}) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::move(fallback);
}

bool bool_or(const json& object, const char* key, bool fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

int int_or(const json& object, const char* key, int fallback) {
  const auto it = object.find(key);
  return it != object.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

int day_index(std::string_view name) {
  static constexpr std::array<std::string_view, 7> kDays{"mon", "tue", "wed", "thu",
                                                         "fri", "sat", "sun"};
  for (std::size_t i = 0; i < kDays.size(); ++i) {
    if (name == kDays[i]) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

std::string resolve_secret(const json& channel, const char* literal_key, const char* env_key,
                           const std::function<std::string(std::string_view)>& env_lookup,
                           std::string& error) {
  const std::string env_name = string_or(channel, env_key, {});
  if (!env_name.empty()) {
    const std::string value = env_lookup ? env_lookup(env_name)
                                         : core::read_env(env_name).value_or(std::string{});
    if (value.empty()) {
      if (error.empty()) {
        error = "environment variable " + env_name + " is not set";
      }
      return {};
    }
    return value;
  }
  return string_or(channel, literal_key, {});
}

}  // namespace

const AlertChannelConfig* AlertRuntimeConfig::find_channel(std::string_view id) const noexcept {
  const auto it = channel_index.find(std::string(id));
  if (it == channel_index.end() || it->second >= channels.size()) {
    return nullptr;
  }
  return &channels[it->second];
}

const RuleNotifyBinding* AlertRuntimeConfig::find_binding(std::string_view camera_id,
                                                          std::string_view rule_id) const noexcept {
  const auto it = binding_index.find(std::string(camera_id) + "|" + std::string(rule_id));
  if (it == binding_index.end() || it->second >= bindings.size()) {
    return nullptr;
  }
  return &bindings[it->second];
}

core::Result<AlertRuntimeConfig> parse_alert_runtime_config(
    const nlohmann::json& document,
    const std::function<std::string(std::string_view)>& env_lookup) {
  if (!document.is_object()) {
    return Error{ErrorCode::invalid_argument, "site config must be a JSON object", "alert_config"};
  }
  AlertRuntimeConfig config;
  std::set<std::string> holidays;
  if (const auto site_it = document.find("site"); site_it != document.end() && site_it->is_object()) {
    config.site_name = string_or(*site_it, "name", {});
    config.site_timezone = string_or(*site_it, "timezone", "UTC");
    if (const auto holidays_it = site_it->find("holidays");
        holidays_it != site_it->end() && holidays_it->is_array()) {
      for (const auto& date : *holidays_it) {
        if (date.is_string()) {
          holidays.insert(date.get<std::string>());
        }
      }
    }
  }
  if (config.site_timezone.empty()) {
    config.site_timezone = "UTC";
  }

  // Quiet-hours schedules (same compilation rules as rule schedules).
  if (const auto schedules_it = document.find("schedules");
      schedules_it != document.end() && schedules_it->is_array()) {
    for (const auto& entry : *schedules_it) {
      if (!entry.is_object()) {
        continue;
      }
      geom::ScheduleSpec spec;
      spec.id = string_or(entry, "id", {});
      spec.timezone = string_or(entry, "timezone", "UTC");
      if (entry.contains("days") && entry.at("days").is_array()) {
        spec.days.fill(false);
        for (const auto& day : entry.at("days")) {
          if (day.is_string()) {
            const int index = day_index(day.get<std::string>());
            if (index >= 0) {
              spec.days[static_cast<std::size_t>(index)] = true;
            }
          }
        }
      }
      spec.full_day = bool_or(entry, "full_day", false);
      if (entry.contains("windows") && entry.at("windows").is_array()) {
        for (const auto& window : entry.at("windows")) {
          if (!window.is_object()) {
            continue;
          }
          const auto start = geom::parse_time_of_day(string_or(window, "start", {}));
          const auto end = geom::parse_time_of_day(string_or(window, "end", {}));
          if (start.has_value() && end.has_value()) {
            spec.windows.push_back(geom::ScheduleWindow{*start, *end});
          }
        }
      }
      if (entry.contains("include_dates") && entry.at("include_dates").is_array()) {
        for (const auto& date : entry.at("include_dates")) {
          if (date.is_string()) {
            spec.include_dates.insert(date.get<std::string>());
          }
        }
      }
      if (entry.contains("exclude_dates") && entry.at("exclude_dates").is_array()) {
        for (const auto& date : entry.at("exclude_dates")) {
          if (date.is_string()) {
            spec.exclude_dates.insert(date.get<std::string>());
          }
        }
      }
      if (entry.contains("calendar") && entry.at("calendar").is_string()) {
        spec.uses_calendar = true;
        spec.calendar_dates = holidays;
        spec.calendar_mode = string_or(entry, "calendar_mode", "exclude") == "include_only"
                                 ? geom::CalendarMode::include_only
                                 : geom::CalendarMode::exclude;
      }
      auto compiled = geom::Schedule::compile(std::move(spec));
      if (!compiled) {
        return compiled.error();
      }
      const std::string schedule_id = compiled.value().spec().id;
      config.schedules.emplace(schedule_id, std::move(compiled.value()));
    }
  }

  // Alert channels.
  if (const json* channels = find_object(document, "alert_channels")) {
    for (const auto& [channel_id, channel] : channels->items()) {
      if (!channel.is_object()) {
        continue;
      }
      AlertChannelConfig parsed;
      parsed.id = channel_id;
      const std::string type = string_or(channel, "type", "webhook");
      parsed.type = type == "telegram" ? ChannelType::telegram : ChannelType::webhook;
      parsed.min_severity = string_or(channel, "min_severity", "low");
      parsed.notify_on_close = bool_or(channel, "notify_on_close", false);
      parsed.attach_snapshot = bool_or(channel, "attach_snapshot", true);
      parsed.send_clip_followup = bool_or(channel, "send_clip_followup", false);
      parsed.quiet_hours_schedule = string_or(channel, "quiet_hours_schedule", {});
      parsed.timeout_seconds = int_or(channel, "timeout_seconds", 10);
      parsed.max_attempts = int_or(channel, "max_attempts", 8);
      parsed.message_template = string_or(channel, "template", {});

      if (!parsed.quiet_hours_schedule.empty() &&
          config.schedules.find(parsed.quiet_hours_schedule) == config.schedules.end()) {
        return Error{ErrorCode::invalid_argument,
                     "alert channel '" + channel_id + "' references unknown quiet-hours schedule '" +
                         parsed.quiet_hours_schedule + "'",
                     "alert_config"};
      }
      if (parsed.type == ChannelType::telegram) {
        std::string error;
        parsed.bot_token = resolve_secret(channel, "bot_token_secret", "bot_token_env",
                                          env_lookup, error);
        if (parsed.bot_token.empty() && error.empty()) {
          error = "telegram channel '" + channel_id + "' has no bot token";
        }
        const std::string chat_env = string_or(channel, "chat_id_env", {});
        if (!chat_env.empty()) {
          parsed.chat_id = env_lookup
                               ? env_lookup(chat_env)
                               : core::read_env(chat_env).value_or(std::string{});
          if (parsed.chat_id.empty() && error.empty()) {
            error = "environment variable " + chat_env + " is not set";
          }
        } else if (const auto chat_it = channel.find("chat_id"); chat_it != channel.end()) {
          if (chat_it->is_string()) {
            parsed.chat_id = chat_it->get<std::string>();
          } else if (chat_it->is_number_integer()) {
            parsed.chat_id = std::to_string(chat_it->get<std::int64_t>());
          }
        }
        if (parsed.chat_id.empty() && error.empty()) {
          error = "telegram channel '" + channel_id + "' has no chat id";
        }
        if (!error.empty()) {
          parsed.resolved = false;
          parsed.resolution_error = error;
        }
      } else {
        std::string error;
        parsed.url = resolve_secret(channel, "url", "url_env", env_lookup, error);
        if (parsed.url.empty() && error.empty()) {
          error = "webhook channel '" + channel_id + "' has no URL";
        }
        parsed.secret = resolve_secret(channel, "secret", "secret_env", env_lookup, error);
        if (parsed.secret.empty() && error.empty()) {
          error = "webhook channel '" + channel_id + "' has no signing secret";
        }
        parsed.public_base_url = string_or(channel, "public_base_url", {});
        while (!parsed.public_base_url.empty() && parsed.public_base_url.back() == '/') {
          parsed.public_base_url.pop_back();
        }
        parsed.include_snapshot_base64 = bool_or(channel, "include_snapshot_base64", false);
        if (const json* headers = find_object(channel, "headers")) {
          for (const auto& [name, value] : headers->items()) {
            if (value.is_string()) {
              parsed.headers[name] = value.get<std::string>();
            }
          }
        }
        if (!error.empty()) {
          parsed.resolved = false;
          parsed.resolution_error = error;
        }
      }
      config.channel_index[parsed.id] = config.channels.size();
      config.channels.push_back(std::move(parsed));
    }
  }

  // Per-rule notify bindings (channel ids + flood-control cap).
  if (const auto cameras_it = document.find("cameras");
      cameras_it != document.end() && cameras_it->is_array()) {
    for (const auto& camera : *cameras_it) {
      if (!camera.is_object()) {
        continue;
      }
      const std::string camera_id = string_or(camera, "id", {});
      const auto rules_it = camera.find("rules");
      if (rules_it == camera.end() || !rules_it->is_array()) {
        continue;
      }
      for (const auto& rule : *rules_it) {
        if (!rule.is_object()) {
          continue;
        }
        RuleNotifyBinding binding;
        binding.camera_id = camera_id;
        binding.rule_id = string_or(rule, "id", {});
        if (rule.contains("notify") && rule.at("notify").is_array()) {
          for (const auto& channel_id : rule.at("notify")) {
            if (channel_id.is_string()) {
              binding.channel_ids.push_back(channel_id.get<std::string>());
            }
          }
        }
        binding.max_alerts_per_hour = int_or(rule, "max_alerts_per_hour", 0);
        if (binding.rule_id.empty()) {
          continue;
        }
        const std::string key = binding.camera_id + "|" + binding.rule_id;
        config.binding_index[key] = config.bindings.size();
        config.bindings.push_back(std::move(binding));
      }
    }
  }
  return config;
}

}  // namespace sentinel::alert
