#include "api/guard_presenter.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/time.hpp"

namespace sentinel::api {
namespace {

using nlohmann::json;

constexpr std::int64_t kDayMs = 86'400'000;
constexpr std::int64_t kLookbackMs = 86'400'000;  // guard alert lookback window

int parse_hhmm(std::string_view text) {
  if (text.size() != 5U || text[2] != ':') {
    return -1;
  }
  const int hour = (text[0] - '0') * 10 + (text[1] - '0');
  const int minute = (text[3] - '0') * 10 + (text[4] - '0');
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
    return -1;
  }
  return hour * 60 + minute;
}

struct LocalParts {
  std::string date;  // YYYY-MM-DD
  int hour = 0;
  int minute = 0;
  int offset_minutes = 0;
};

std::optional<LocalParts> local_parts(std::int64_t utc_ms, std::string_view timezone) {
  const auto local = core::format_local_ms(utc_ms, timezone);
  if (!local) {
    return std::nullopt;
  }
  const std::string& text = local.value();
  if (text.size() < 25U) {
    return std::nullopt;
  }
  LocalParts parts;
  parts.date = text.substr(0, 10);
  parts.hour = (text[11] - '0') * 10 + (text[12] - '0');
  parts.minute = (text[14] - '0') * 10 + (text[15] - '0');
  const int sign = text[19] == '-' ? -1 : 1;
  const int off_hour = (text[20] - '0') * 10 + (text[21] - '0');
  const int off_minute = (text[23] - '0') * 10 + (text[24] - '0');
  parts.offset_minutes = sign * (off_hour * 60 + off_minute);
  return parts;
}

// Converts a local wall-clock date + time in `timezone` to UTC ms. Resolves
// the timezone offset at the target instant (two iterations cover DST edges).
std::optional<std::int64_t> local_wall_to_utc_ms(std::string_view timezone,
                                                 const std::string& date, int hour, int minute) {
  char buffer[40];
  const int written = std::snprintf(buffer, sizeof(buffer), "%sT%02d:%02d:00.000Z", date.c_str(),
                                    hour, minute);
  if (written <= 0) {
    return std::nullopt;
  }
  const auto parsed = core::parse_utc_ms(std::string_view(buffer, static_cast<std::size_t>(written)));
  if (!parsed) {
    return std::nullopt;
  }
  const std::int64_t local_ms = parsed.value();
  try {
    const std::chrono::time_zone* zone = std::chrono::locate_zone(std::string(timezone));
    using namespace std::chrono;
    const auto instant = [](std::int64_t ms) {
      return sys_time<milliseconds>(milliseconds{ms});
    };
    auto offset = duration_cast<milliseconds>(zone->get_info(instant(local_ms)).offset).count();
    auto guess = local_ms - offset;
    offset = duration_cast<milliseconds>(zone->get_info(instant(guess)).offset).count();
    return local_ms - offset;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::string shift_date_offset(const std::string& date, int days) {
  const auto parsed = core::parse_utc_ms(date + "T00:00:00.000Z");
  if (!parsed) {
    return date;
  }
  return core::format_utc_ms(parsed.value() + static_cast<std::int64_t>(days) * kDayMs).substr(0, 10);
}

struct ShiftWindow {
  std::string id;
  std::string name;
  std::string start;
  std::string end;
  std::int64_t start_utc_ms = 0;
  std::int64_t end_utc_ms = 0;
};

std::optional<ShiftWindow> active_shift_window(const json& document, std::int64_t now_ms) {
  const json* site = nullptr;
  if (document.contains("site") && document.at("site").is_object()) {
    site = &document.at("site");
  }
  if (site == nullptr || !site->contains("shifts") || !site->at("shifts").is_array()) {
    return std::nullopt;
  }
  std::string timezone = "UTC";
  if (site->contains("timezone") && site->at("timezone").is_string()) {
    timezone = site->at("timezone").get<std::string>();
  }
  const auto parts = local_parts(now_ms, timezone);
  if (!parts.has_value()) {
    return std::nullopt;
  }
  const int now_minutes = parts->hour * 60 + parts->minute;
  for (const auto& shift : site->at("shifts")) {
    if (!shift.is_object()) {
      continue;
    }
    const std::string start_text = shift.value("start", std::string{});
    const std::string end_text = shift.value("end", std::string{});
    const int start = parse_hhmm(start_text);
    const int end = parse_hhmm(end_text);
    if (start < 0 || end < 0 || start == end) {
      continue;
    }
    const bool overnight = start > end;
    const bool active = overnight ? (now_minutes >= start || now_minutes < end)
                                  : (now_minutes >= start && now_minutes < end);
    if (!active) {
      continue;
    }
    ShiftWindow window;
    window.id = shift.value("id", std::string{});
    window.name = shift.value("name", window.id);
    window.start = start_text;
    window.end = end_text;
    std::string start_date = parts->date;
    std::string end_date = parts->date;
    if (overnight) {
      if (now_minutes < end) {
        start_date = shift_date_offset(parts->date, -1);
      } else {
        end_date = shift_date_offset(parts->date, 1);
      }
    }
    const auto start_utc =
        local_wall_to_utc_ms(timezone, start_date, start / 60, start % 60);
    const auto end_utc = local_wall_to_utc_ms(timezone, end_date, end / 60, end % 60);
    if (!start_utc || !end_utc) {
      return std::nullopt;
    }
    window.start_utc_ms = start_utc.value();
    window.end_utc_ms = end_utc.value();
    if (window.end_utc_ms <= window.start_utc_ms) {
      window.end_utc_ms = window.start_utc_ms + kDayMs;
    }
    return window;
  }
  return std::nullopt;
}

struct RuleView {
  std::string rule_name;
  std::string rule_type;
  std::vector<std::string> target_classes;
  bool wildcard_classes = false;
  std::string schedule = "always";
  json params = json::object();
  std::string zone_name;
};

std::vector<std::string> event_subject_classes(const store::EventRecord& event) {
  std::vector<std::string> classes;
  const auto add_unique = [&classes](const std::string& name) {
    if (!name.empty() && std::find(classes.begin(), classes.end(), name) == classes.end()) {
      classes.push_back(name);
    }
  };
  if (event.subjects_json.has_value() && !event.subjects_json->empty()) {
    try {
      const json subjects = json::parse(*event.subjects_json);
      if (subjects.is_array()) {
        for (const auto& subject : subjects) {
          if (!subject.is_object()) {
            continue;
          }
          if (subject.contains("class_name") && subject.at("class_name").is_string()) {
            add_unique(subject.at("class_name").get<std::string>());
          } else if (subject.contains("class") && subject.at("class").is_string()) {
            add_unique(subject.at("class").get<std::string>());
          }
        }
      }
    } catch (const std::exception&) {
      // Ignore malformed subject metadata and fall back to the rule classes.
    }
  }
  if (classes.empty() && event.metrics_json.has_value()) {
    try {
      const json metrics = json::parse(*event.metrics_json);
      if (metrics.is_object() && metrics.contains("class_name") &&
          metrics.at("class_name").is_string()) {
        add_unique(metrics.at("class_name").get<std::string>());
      }
    } catch (const std::exception&) {
      // Ignore malformed metrics.
    }
  }
  return classes;
}

const json* find_camera(const json& document, std::string_view camera_id) {
  if (!document.contains("cameras") || !document.at("cameras").is_array()) {
    return nullptr;
  }
  for (const auto& camera : document.at("cameras")) {
    if (camera.is_object() && camera.value("id", std::string{}) == camera_id) {
      return &camera;
    }
  }
  return nullptr;
}

RuleView build_rule_view(const json& document, const store::EventRecord& event) {
  RuleView view;
  view.rule_name = event.rule_name;
  view.rule_type = event.rule_type;
  if (const json* camera = find_camera(document, event.camera_id); camera != nullptr) {
    if (event.zone_id.has_value() && camera->contains("zones") && camera->at("zones").is_array()) {
      for (const auto& zone : camera->at("zones")) {
        if (zone.is_object() && zone.value("id", std::string{}) == *event.zone_id) {
          view.zone_name = zone.value("name", std::string{});
          break;
        }
      }
    }
    if (camera->contains("rules") && camera->at("rules").is_array()) {
      for (const auto& rule : camera->at("rules")) {
        if (!rule.is_object() || rule.value("id", std::string{}) != event.rule_id) {
          continue;
        }
        if (event.rule_name.empty()) {
          view.rule_name = rule.value("name", std::string{});
        }
        if (event.rule_type.empty()) {
          view.rule_type = rule.value("type", std::string{});
        }
        if (rule.contains("target_classes") && rule.at("target_classes").is_array()) {
          for (const auto& item : rule.at("target_classes")) {
            if (item.is_string()) {
              const std::string value = item.get<std::string>();
              if (value == "*") {
                view.wildcard_classes = true;
              } else {
                view.target_classes.push_back(value);
              }
            }
          }
          if (view.target_classes.empty()) {
            view.wildcard_classes = true;
          }
        }
        view.schedule = rule.value("schedule", std::string("always"));
        if (rule.contains("params") && rule.at("params").is_object()) {
          view.params = rule.at("params");
        }
        break;
      }
    }
  }
  if (view.zone_name.empty() && event.zone_id.has_value()) {
    view.zone_name = *event.zone_id;
  }
  return view;
}

std::string capitalize(std::string text) {
  if (!text.empty()) {
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
  }
  return text;
}

std::string duration_text(double seconds) {
  if (seconds <= 0.0) {
    return {};
  }
  if (seconds >= 60.0) {
    const long minutes = std::lround(seconds / 60.0);
    return std::to_string(minutes) + (minutes == 1 ? " minute" : " minutes");
  }
  const double rounded = std::round(seconds * 10.0) / 10.0;
  if (std::fabs(rounded - std::round(rounded)) < 0.05) {
    const long value = std::lround(rounded);
    return std::to_string(value) + (value == 1 ? " second" : " seconds");
  }
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.1f seconds", rounded);
  return buffer;
}

std::string format_local_clock(int hour, int minute) {
  const bool pm = hour >= 12;
  int display = hour % 12;
  if (display == 0) {
    display = 12;
  }
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "%d:%02d %s", display, minute, pm ? "PM" : "AM");
  return buffer;
}

bool contains(const std::vector<std::string>& values, std::string_view needle) {
  return std::find(values.begin(), values.end(), needle) != values.end();
}

struct PlainText {
  std::string title;
  std::string why;
  std::string zone_name;
  std::string detected;
};

PlainText plain_text_for(const RuleView& view, const std::string& time_text,
                         const std::vector<std::string>& subject_classes) {
  PlainText out;
  out.zone_name = view.zone_name.empty() ? "the camera area" : view.zone_name;
  std::string class_lower = "activity";
  if (!view.wildcard_classes && !view.target_classes.empty()) {
    class_lower = view.target_classes.front();
  } else if (!subject_classes.empty()) {
    class_lower = subject_classes.front();
  }
  const std::string class_cap = capitalize(class_lower);
  out.detected = class_cap;
  const std::string& zone = out.zone_name;
  const std::string& type = view.rule_type;
  if (type == "zone_presence") {
    out.title = class_cap + " near " + zone + " (" + time_text + ")";
  } else if (type == "loitering") {
    out.title = class_cap + " lingering near " + zone + " (" + time_text + ")";
  } else if (type == "stationary") {
    const bool vehicle = contains({"car", "truck", "bus", "motorcycle"}, class_lower);
    out.title = class_cap + (vehicle ? " parked in " : " stopped in ") + zone + " (" + time_text +
                ")";
  } else if (type == "wrong_direction") {
    out.title = class_cap + " going the wrong way near " + zone + " (" + time_text + ")";
  } else if (type == "proximity") {
    out.title = "People close together near " + zone + " (" + time_text + ")";
  } else if (type == "crowding") {
    out.title = "Group gathered near " + zone + " (" + time_text + ")";
  } else if (type == "line_crossing") {
    out.title = class_cap + " crossed " + zone + " (" + time_text + ")";
  } else if (type == "baseline_anomaly") {
    out.title = "Unusual activity near " + zone + " (" + time_text + ")";
  } else {
    out.title = (view.rule_name.empty() ? std::string("Activity") : view.rule_name) + " (" +
                time_text + ")";
  }

  const double dwell = view.params.value("min_dwell_seconds", 0.0);
  std::string base;
  if (type == "zone_presence" || type == "loitering") {
    if (dwell > 0.0) {
      base = class_cap + " stayed in " + zone + " for more than " + duration_text(dwell);
    } else {
      base = class_cap + " was seen in " + zone;
    }
  } else if (type == "stationary") {
    if (dwell > 0.0) {
      base = class_cap + " stayed in " + zone + " for more than " + duration_text(dwell) +
             " without moving";
    } else {
      base = class_cap + " stayed in " + zone + " without moving";
    }
  } else if (type == "wrong_direction") {
    base = class_cap + " moved against the allowed direction in " + zone;
  } else if (type == "proximity") {
    base = "Two people stayed close together in " + zone;
    if (dwell > 0.0) {
      base += " for more than " + duration_text(dwell);
    }
  } else if (type == "crowding") {
    base = "More people gathered in " + zone + " than expected";
    if (dwell > 0.0) {
      base += " for more than " + duration_text(dwell);
    }
  } else if (type == "line_crossing") {
    base = class_cap + " crossed the line in " + zone;
  } else if (type == "baseline_anomaly") {
    base = "Activity in " + zone + " was unusual compared with the normal pattern";
  } else {
    base = "The rule \"" + view.rule_name + "\" matched in " + zone;
  }
  if (!view.schedule.empty() && view.schedule != "always") {
    base += " during its scheduled hours";
  }
  base += ".";
  out.why = std::move(base);
  return out;
}

json guard_ui_json(const json& document) {
  json ui{{"sound_enabled_default", true},
          {"chime_volume", 0.3},
          {"autoplay_clip", true},
          {"clip_preview_seconds", 10},
          {"show_offline_notices", true}};
  if (document.contains("runtime") && document.at("runtime").is_object()) {
    const json& runtime = document.at("runtime");
    if (runtime.contains("guard_ui") && runtime.at("guard_ui").is_object()) {
      const json& configured = runtime.at("guard_ui");
      for (const auto& [key, value] : configured.items()) {
        ui[key] = value;
      }
    }
  }
  return ui;
}

json alert_card(const json& document, const store::EventRecord& event) {
  const std::string timezone = [&] {
    if (document.contains("site") && document.at("site").is_object()) {
      return document.at("site").value("timezone", std::string("UTC"));
    }
    return std::string("UTC");
  }();
  std::string camera_name = event.camera_id;
  if (const json* camera = find_camera(document, event.camera_id); camera != nullptr) {
    camera_name = camera->value("name", event.camera_id);
  }
  const RuleView view = build_rule_view(document, event);
  const std::string time_text = format_plain_time(event.started_at_utc, timezone);
  const PlainText text = plain_text_for(view, time_text, event_subject_classes(event));
  json card;
  card["event_id"] = event.id;
  card["title"] = text.title;
  card["detected"] = text.detected;
  card["subtitle"] = camera_name;
  card["why"] = text.why;
  card["severity"] = event.severity;
  card["camera_id"] = event.camera_id;
  card["camera_name"] = camera_name;
  card["zone_id"] = event.zone_id.value_or("");
  card["zone_name"] = text.zone_name;
  card["local_time"] = time_text;
  card["started_at_utc"] = event.started_at_utc;
  card["event_state"] = event.event_state;
  card["operator_status"] = event.operator_status;
  card["clip_status"] = event.clip_status;
  const bool has_snapshot = event.snapshot_path.has_value() && !event.snapshot_path->empty();
  const bool has_clip = event.clip_path.has_value() && !event.clip_path->empty();
  card["has_snapshot"] = has_snapshot;
  card["has_clip"] = has_clip;
  card["snapshot_url"] = has_snapshot ? json("/api/events/" + event.id + "/snapshot") : json(nullptr);
  card["clip_url"] = has_clip ? json("/api/events/" + event.id + "/clip") : json(nullptr);
  return card;
}

}  // namespace

std::string format_plain_time(std::string_view utc_text, std::string_view timezone) {
  const auto parsed = core::parse_utc_ms(utc_text);
  if (!parsed) {
    return std::string(utc_text);
  }
  const auto parts = local_parts(parsed.value(), timezone);
  if (!parts.has_value()) {
    return std::string(utc_text);
  }
  return format_local_clock(parts->hour, parts->minute);
}

std::optional<nlohmann::json> current_shift_json(const nlohmann::json& document,
                                                 std::int64_t now_utc_ms) {
  const auto window = active_shift_window(document, now_utc_ms);
  if (!window.has_value()) {
    return std::nullopt;
  }
  return json{{"id", window->id},
              {"name", window->name},
              {"start", window->start},
              {"end", window->end},
              {"start_utc", core::format_utc_ms(window->start_utc_ms)},
              {"end_utc", core::format_utc_ms(window->end_utc_ms)}};
}

nlohmann::json build_guard_overview(const nlohmann::json& document, store::EventRepo& events,
                                    store::HealthRepo& health, std::int64_t now_utc_ms,
                                    std::optional<double> disk_usage_ratio) {
  json result = json::object();
  std::string timezone = "UTC";
  if (document.contains("site") && document.at("site").is_object()) {
    result["site_name"] = document.at("site").value("name", std::string{});
    timezone = document.at("site").value("timezone", std::string("UTC"));
  } else {
    result["site_name"] = "";
  }
  result["server_time_utc"] = core::format_utc_ms(now_utc_ms);

  const json shift = current_shift_json(document, now_utc_ms);
  result["shift"] = shift.is_null() ? json(nullptr) : shift;
  const json guard_ui = guard_ui_json(document);
  result["guard_ui"] = guard_ui;

  std::map<std::string, store::CameraHealthRow> health_rows;
  if (const auto listed = health.list(); listed) {
    for (const auto& row : listed.value()) {
      health_rows[row.camera_id] = row;
    }
  }
  json notices = json::array();
  json camera_list = json::array();
  int total_cameras = 0;
  int online_cameras = 0;
  const bool show_offline = guard_ui.value("show_offline_notices", true);
  if (document.contains("cameras") && document.at("cameras").is_array()) {
    for (const auto& camera : document.at("cameras")) {
      if (!camera.is_object() || !camera.value("enabled", false)) {
        continue;
      }
      ++total_cameras;
      const std::string camera_id = camera.value("id", std::string{});
      const std::string camera_name = camera.value("name", camera_id);
      const auto it = health_rows.find(camera_id);
      const std::string state = it != health_rows.end() ? it->second.state : "unknown";
      json zones = json::array();
      if (camera.contains("zones") && camera.at("zones").is_array()) {
        for (const auto& zone : camera.at("zones")) {
          if (zone.is_object()) {
            zones.push_back(json{{"id", zone.value("id", std::string{})},
                                 {"name", zone.value("name", zone.value("id", std::string{}))}});
          }
        }
      }
      camera_list.push_back(json{{"id", camera_id},
                                 {"name", camera_name},
                                 {"state", state},
                                 {"zones", std::move(zones)}});
      if (state == "streaming") {
        ++online_cameras;
      } else if (show_offline &&
                 (state == "failed" || state == "failed_auth" || state == "reconnecting" ||
                  state == "stopped")) {
        notices.push_back(json{{"level", "warning"},
                               {"message", "Camera " + camera_name + " is offline — check with IT"}});
      }
    }
  }
  result["cameras"] = json{{"total", total_cameras},
                           {"online", online_cameras},
                           {"offline", total_cameras - online_cameras}};
  result["camera_list"] = std::move(camera_list);

  double disk_warn = 0.80;
  if (document.contains("runtime") && document.at("runtime").is_object()) {
    const json& runtime = document.at("runtime");
    if (runtime.contains("evidence") && runtime.at("evidence").is_object()) {
      disk_warn = runtime.at("evidence").value("disk_warn_ratio", 0.80);
    }
  }
  if (disk_usage_ratio.has_value() && *disk_usage_ratio >= disk_warn) {
    notices.push_back(
        json{{"level", "warning"}, {"message", "Storage is getting full — notify admin"}});
  }
  result["notices"] = std::move(notices);

  store::EventQuery query;
  query.operator_status = "unreviewed";
  query.from_utc = core::format_utc_ms(now_utc_ms - kLookbackMs);
  query.limit = 20;
  json alerts = json::array();
  if (const auto listed = events.list_filtered(query); listed) {
    for (const auto& event : listed.value()) {
      alerts.push_back(alert_card(document, event));
    }
  }
  const bool all_clear = alerts.empty();
  result["all_clear"] = all_clear;
  result["unresolved_count"] = alerts.size();
  result["alerts"] = std::move(alerts);

  store::EventQuery recent_query;
  recent_query.from_utc = core::format_utc_ms(now_utc_ms - kLookbackMs);
  recent_query.limit = 10;
  json recent_events = json::array();
  if (const auto listed = events.list_filtered(recent_query); listed) {
    for (const auto& event : listed.value()) {
      recent_events.push_back(alert_card(document, event));
    }
  }
  result["recent_events"] = std::move(recent_events);
  return result;
}

nlohmann::json build_alert_card(const nlohmann::json& document, const store::EventRecord& event) {
  return alert_card(document, event);
}

nlohmann::json build_notifications(const nlohmann::json& document, store::EventRepo& events,
                                   std::int64_t now_utc_ms) {
  store::EventQuery query;
  query.operator_status = "unreviewed";
  query.from_utc = core::format_utc_ms(now_utc_ms - kLookbackMs);
  query.limit = 20;
  json alerts = json::array();
  if (const auto listed = events.list_filtered(query); listed) {
    for (const auto& event : listed.value()) {
      alerts.push_back(alert_card(document, event));
    }
  }
  return json{{"alerts", alerts},
              {"count", alerts.size()},
              {"server_time_utc", core::format_utc_ms(now_utc_ms)}};
}

nlohmann::json build_guard_shift_summary(const nlohmann::json& document, store::EventRepo& events,
                                         std::int64_t now_utc_ms) {
  json result = json::object();
  if (document.contains("site") && document.at("site").is_object()) {
    result["site_name"] = document.at("site").value("name", std::string{});
  } else {
    result["site_name"] = "";
  }
  result["generated_at_utc"] = core::format_utc_ms(now_utc_ms);

  std::int64_t window_start = now_utc_ms - 12 * 3'600'000LL;
  std::int64_t window_end = now_utc_ms;
  const auto shift = active_shift_window(document, now_utc_ms);
  if (shift.has_value()) {
    window_start = shift->start_utc_ms;
    window_end = shift->end_utc_ms;
    result["shift"] = json{{"id", shift->id},
                           {"name", shift->name},
                           {"start", shift->start},
                           {"end", shift->end},
                           {"start_utc", core::format_utc_ms(window_start)},
                           {"end_utc", core::format_utc_ms(window_end)}};
  } else {
    result["shift"] = nullptr;
  }
  result["period_start_utc"] = core::format_utc_ms(window_start);
  result["period_end_utc"] = core::format_utc_ms(window_end);

  int total = 0;
  int checked = 0;
  int authorized = 0;
  int ignored = 0;
  int uncertain = 0;
  int unreviewed = 0;
  std::map<std::string, int> by_rule;
  json unresolved_items = json::array();
  if (const auto listed =
          events.list_started_between(core::format_utc_ms(window_start),
                                      core::format_utc_ms(window_end), 5000);
      listed) {
    for (const auto& event : listed.value()) {
      ++total;
      by_rule[event.rule_id] += 1;
      if (event.operator_status == "confirmed") {
        ++checked;
      } else if (event.operator_status == "authorized") {
        ++authorized;
      } else if (event.operator_status == "false_positive") {
        ++ignored;
      } else if (event.operator_status == "uncertain") {
        ++uncertain;
      } else {
        ++unreviewed;
        if (unresolved_items.size() < 10U) {
          unresolved_items.push_back(alert_card(document, event));
        }
      }
    }
  }
  result["counts"] = json{{"total", total},
                          {"checked", checked},
                          {"authorized", authorized},
                          {"ignored", ignored},
                          {"uncertain", uncertain},
                          {"unreviewed", unreviewed}};
  json rules = json::array();
  for (const auto& [rule_id, count] : by_rule) {
    rules.push_back(json{{"rule_id", rule_id}, {"count", count}});
  }
  result["by_rule"] = std::move(rules);
  result["unresolved_items"] = std::move(unresolved_items);
  return result;
}

}  // namespace sentinel::api
