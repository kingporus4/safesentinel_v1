#include "core/config.hpp"

#include "core/time.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <fstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json-schema.hpp>

#include "config/site_config_schema_generated.hpp"

namespace sentinel::core::config {
namespace {

using Json = nlohmann::json;

constexpr std::string_view kAlwaysSchedule = "always";
constexpr double kMinPolygonArea = 0.0001;
constexpr double kGeometryEpsilon = 1e-12;

std::string escape_pointer_token(std::string_view token) {
  std::string out;
  out.reserve(token.size());
  for (const char ch : token) {
    if (ch == '~') {
      out += "~0";
    } else if (ch == '/') {
      out += "~1";
    } else {
      out += ch;
    }
  }
  return out;
}

std::string append_path(std::string_view base, std::string_view token) {
  std::string out(base);
  out += '/';
  out += escape_pointer_token(token);
  return out;
}

std::string append_index(std::string_view base, std::size_t index) {
  return append_path(base, std::to_string(index));
}

std::string format_double(double value) { return Json(value).dump(); }

std::string format_issue(const ValidationIssue& issue) {
  if (issue.path.empty()) {
    return issue.message;
  }
  return issue.path + ": " + issue.message;
}

class CollectingErrorHandler final : public nlohmann::json_schema::error_handler {
 public:
  explicit CollectingErrorHandler(ValidationReport& report) : report_(report) {}

  void error(const nlohmann::json::json_pointer& pointer, const nlohmann::json& /*instance*/,
             const std::string& message) override {
    report_.add_error(pointer.to_string(), "schema", message);
  }

 private:
  ValidationReport& report_;
};

struct Point {
  double x = 0.0;
  double y = 0.0;
};

Point read_point(const Json& value) {
  return Point{value.at(static_cast<std::size_t>(0)).get<double>(),
               value.at(static_cast<std::size_t>(1)).get<double>()};
}

double point_distance(const Point& a, const Point& b) {
  return std::hypot(a.x - b.x, a.y - b.y);
}

double cross(const Point& origin, const Point& a, const Point& b) {
  return (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
}

bool point_on_segment(const Point& a, const Point& b, const Point& p) {
  return p.x >= std::min(a.x, b.x) - kGeometryEpsilon &&
         p.x <= std::max(a.x, b.x) + kGeometryEpsilon &&
         p.y >= std::min(a.y, b.y) - kGeometryEpsilon &&
         p.y <= std::max(a.y, b.y) + kGeometryEpsilon;
}

bool segments_intersect(const Point& a, const Point& b, const Point& c, const Point& d) {
  const double d1 = cross(c, d, a);
  const double d2 = cross(c, d, b);
  const double d3 = cross(a, b, c);
  const double d4 = cross(a, b, d);
  const bool straddles_cd = (d1 > kGeometryEpsilon && d2 < -kGeometryEpsilon) ||
                            (d1 < -kGeometryEpsilon && d2 > kGeometryEpsilon);
  const bool straddles_ab = (d3 > kGeometryEpsilon && d4 < -kGeometryEpsilon) ||
                            (d3 < -kGeometryEpsilon && d4 > kGeometryEpsilon);
  if (straddles_cd && straddles_ab) {
    return true;
  }
  if (std::abs(d1) <= kGeometryEpsilon && point_on_segment(c, d, a)) {
    return true;
  }
  if (std::abs(d2) <= kGeometryEpsilon && point_on_segment(c, d, b)) {
    return true;
  }
  if (std::abs(d3) <= kGeometryEpsilon && point_on_segment(a, b, c)) {
    return true;
  }
  if (std::abs(d4) <= kGeometryEpsilon && point_on_segment(a, b, d)) {
    return true;
  }
  return false;
}

double polygon_area(const std::vector<Point>& points) {
  double twice_area = 0.0;
  const std::size_t count = points.size();
  for (std::size_t i = 0; i < count; ++i) {
    const Point& a = points[i];
    const Point& b = points[(i + 1) % count];
    twice_area += a.x * b.y - b.x * a.y;
  }
  return std::abs(twice_area) * 0.5;
}

int parse_hhmm(std::string_view text) {
  if (text.size() != 5) {
    return -1;
  }
  const int hours = (text[0] - '0') * 10 + (text[1] - '0');
  const int minutes = (text[3] - '0') * 10 + (text[4] - '0');
  return hours * 60 + minutes;
}

// Half-open minute intervals [begin, end) within a day, split at midnight.
std::vector<std::pair<int, int>> shift_intervals(int start_minute, int end_minute) {
  std::vector<std::pair<int, int>> intervals;
  if (start_minute == end_minute) {
    intervals.emplace_back(0, 1440);
  } else if (start_minute < end_minute) {
    intervals.emplace_back(start_minute, end_minute);
  } else {
    intervals.emplace_back(start_minute, 1440);
    intervals.emplace_back(0, end_minute);
  }
  return intervals;
}

bool intervals_overlap(const std::vector<std::pair<int, int>>& first,
                       const std::vector<std::pair<int, int>>& second) {
  for (const auto& [a_begin, a_end] : first) {
    for (const auto& [b_begin, b_end] : second) {
      if (a_begin < b_end && b_begin < a_end) {
        return true;
      }
    }
  }
  return false;
}

struct PersistenceProfile {
  int min_hits = 3;
  double window_seconds = 2.0;
  double release_seconds = 1.5;
};

PersistenceProfile default_persistence(std::string_view rule_type) {
  if (rule_type == "loitering") return PersistenceProfile{5, 5.0, 3.0};
  if (rule_type == "stationary") return PersistenceProfile{5, 6.0, 5.0};
  if (rule_type == "wrong_direction") return PersistenceProfile{3, 2.0, 1.0};
  if (rule_type == "proximity") return PersistenceProfile{2, 1.0, 1.0};
  if (rule_type == "crowding") return PersistenceProfile{3, 3.0, 3.0};
  if (rule_type == "line_crossing") return PersistenceProfile{1, 1.0, 0.5};
  return PersistenceProfile{3, 2.0, 1.5};
}

bool has_fixed_persistence(std::string_view rule_type) {
  return rule_type == "zone_presence" || rule_type == "loitering" || rule_type == "stationary" ||
         rule_type == "wrong_direction" || rule_type == "proximity" || rule_type == "crowding" ||
         rule_type == "line_crossing";
}

PersistenceProfile effective_persistence(std::string_view rule_type, const Json& rule) {
  PersistenceProfile profile = default_persistence(rule_type);
  if (rule.contains("persistence")) {
    const Json& persistence = rule.at("persistence");
    if (persistence.contains("min_hits")) {
      profile.min_hits = persistence.at("min_hits").get<int>();
    }
    if (persistence.contains("window_seconds")) {
      profile.window_seconds = persistence.at("window_seconds").get<double>();
    }
    if (persistence.contains("release_seconds")) {
      profile.release_seconds = persistence.at("release_seconds").get<double>();
    }
  }
  return profile;
}

class SemanticValidator {
 public:
  explicit SemanticValidator(ValidationReport& report) : report_(report) {}

  void run(const Json& document) {
    const Json& runtime = document.at("runtime");
    const Json& channels = document.at("alert_channels");

    validate_timezone(document.at("site").at("timezone").get<std::string>(), "/site/timezone");
    validate_shifts(document.at("site"));
    const ScheduleIds schedule_ids = validate_schedules(document.at("schedules"));
    const ModelClasses model_classes = validate_models(document.at("models"));
    validate_runtime(runtime, model_classes);
    validate_channels(channels, schedule_ids);
    validate_cameras(document.at("cameras"), runtime, model_classes, schedule_ids, channels);
  }

  void validate_timezone(const std::string& timezone, const std::string& path) {
    if (!core::is_valid_iana_timezone(timezone)) {
      report_.add_error(path, "invalid_timezone",
                        "unknown IANA timezone '" + timezone + "'");
    }
  }

 private:
  using ScheduleIds = std::unordered_set<std::string>;
  using ClassNames = std::unordered_set<std::string>;
  using ModelClasses = std::unordered_map<std::string, ClassNames>;

  struct RuleContext {
    std::string camera_id;
    std::string model_id;
    double analysis_fps = 3.0;
    bool baseline_enabled = true;
    const ClassNames* model_classes = nullptr;
    const ScheduleIds* schedule_ids = nullptr;
    const Json* channels = nullptr;
    const std::unordered_map<std::string, std::string>* zone_paths = nullptr;
    const std::unordered_set<std::string>* zones_with_direction = nullptr;
  };

  void record_unique_id(std::unordered_map<std::string, std::string>& seen, const std::string& id,
                        const std::string& path, std::string_view scope) {
    const auto [position, inserted] = seen.emplace(id, path);
    if (!inserted) {
      report_.add_error(path, "duplicate_id",
                        "duplicate " + std::string(scope) + " id '" + id + "' (first defined at " +
                            position->second + ")");
    }
  }

  void validate_shifts(const Json& site) {
    if (!site.contains("shifts")) {
      return;
    }
    const Json& shifts = site.at("shifts");
    struct ParsedShift {
      std::string id;
      std::string path;
      std::vector<std::pair<int, int>> intervals;
    };
    std::vector<ParsedShift> parsed;
    std::unordered_map<std::string, std::string> seen_ids;
    for (std::size_t i = 0; i < shifts.size(); ++i) {
      const Json& shift = shifts.at(i);
      const std::string path = append_index("/site/shifts", i);
      const std::string id = shift.at("id").get<std::string>();
      record_unique_id(seen_ids, id, append_path(path, "id"), "shift");
      const int start = parse_hhmm(shift.at("start").get<std::string>());
      const int end = parse_hhmm(shift.at("end").get<std::string>());
      parsed.push_back(ParsedShift{id, path, shift_intervals(start, end)});
    }
    for (std::size_t i = 0; i < parsed.size(); ++i) {
      for (std::size_t j = i + 1; j < parsed.size(); ++j) {
        if (intervals_overlap(parsed[i].intervals, parsed[j].intervals)) {
          report_.add_error(parsed[j].path, "invalid_shift",
                            "shift '" + parsed[j].id + "' overlaps shift '" + parsed[i].id + "'");
        }
      }
    }
    if (parsed.empty()) {
      return;
    }
    std::unordered_set<int> covered_minutes;
    for (const ParsedShift& shift : parsed) {
      for (const auto& [begin, end] : shift.intervals) {
        for (int minute = begin; minute < end; ++minute) {
          covered_minutes.insert(minute);
        }
      }
    }
    constexpr std::size_t kMinutesPerDay = 1440;
    if (covered_minutes.size() < kMinutesPerDay) {
      report_.add_warning("/site/shifts", "shift_coverage_gap",
                          "site shifts leave " +
                              std::to_string(kMinutesPerDay - covered_minutes.size()) +
                              " minutes of the day uncovered; covering all 24 hours is recommended");
    }
  }

  ScheduleIds validate_schedules(const Json& schedules) {
    ScheduleIds ids;
    std::unordered_map<std::string, std::string> seen_ids;
    for (std::size_t i = 0; i < schedules.size(); ++i) {
      const Json& schedule = schedules.at(i);
      const std::string path = append_index("/schedules", i);
      const std::string id = schedule.at("id").get<std::string>();
      record_unique_id(seen_ids, id, append_path(path, "id"), "schedule");
      if (id == kAlwaysSchedule) {
        report_.add_error(append_path(path, "id"), "reserved_id",
                          "schedule id 'always' is reserved and cannot be defined");
      }
      validate_timezone(schedule.at("timezone").get<std::string>(),
                        append_path(path, "timezone"));
      ids.insert(id);
      const bool full_day = schedule.value("full_day", false);
      if (full_day || !schedule.contains("windows")) {
        continue;
      }
      const Json& windows = schedule.at("windows");
      const std::string windows_path = append_path(path, "windows");
      for (std::size_t w = 0; w < windows.size(); ++w) {
        const Json& window = windows.at(w);
        if (window.at("start").get<std::string>() == window.at("end").get<std::string>()) {
          report_.add_error(append_path(append_index(windows_path, w), "end"), "invalid_schedule",
                            "window start and end must differ unless the schedule sets full_day to "
                            "true");
        }
      }
    }
    return ids;
  }

  ModelClasses validate_models(const Json& models) {
    ModelClasses classes;
    for (const auto& [model_id, entry] : models.items()) {
      ClassNames names;
      for (const auto& [class_id, class_name] : entry.at("class_map").items()) {
        static_cast<void>(class_id);
        names.insert(class_name.get<std::string>());
      }
      classes.emplace(model_id, std::move(names));
    }
    return classes;
  }

  void validate_runtime(const Json& runtime, const ModelClasses& model_classes) {
    const double analysis_fps = runtime.at("analysis_fps").get<double>();
    const double evidence_fps = runtime.at("evidence_fps").get<double>();
    if (evidence_fps < analysis_fps) {
      report_.add_warning("/runtime/evidence_fps", "evidence_fps_below_analysis_fps",
                          "evidence_fps " + format_double(evidence_fps) +
                              " is below analysis_fps " + format_double(analysis_fps) +
                              "; evidence clips will hold fewer frames than analysis sees");
    }
    const std::string model_id = runtime.at("inference").at("model_id").get<std::string>();
    if (model_classes.find(model_id) == model_classes.end()) {
      report_.add_error("/runtime/inference/model_id", "unknown_model",
                        "model_id '" + model_id + "' is not defined in models");
    }
    const Json& evidence = runtime.at("evidence");
    const double warn_ratio = evidence.value("disk_warn_ratio", 0.80);
    const double critical_ratio = evidence.value("disk_critical_ratio", 0.90);
    if (warn_ratio >= critical_ratio) {
      report_.add_error("/runtime/evidence/disk_warn_ratio", "invalid_value",
                        "disk_warn_ratio " + format_double(warn_ratio) +
                            " must be below disk_critical_ratio " + format_double(critical_ratio));
    }
  }

  void validate_channels(const Json& channels, const ScheduleIds& schedule_ids) {
    for (const auto& [channel_id, channel] : channels.items()) {
      if (!channel.contains("quiet_hours_schedule") ||
          channel.at("quiet_hours_schedule").is_null()) {
        continue;
      }
      const std::string schedule_id = channel.at("quiet_hours_schedule").get<std::string>();
      if (schedule_ids.find(schedule_id) == schedule_ids.end()) {
        const std::string path = append_path(append_path("/alert_channels", channel_id),
                                             "quiet_hours_schedule");
        report_.add_error(path, "unknown_reference", "schedule '" + schedule_id + "' is not defined");
      }
    }
  }

  void validate_cameras(const Json& cameras, const Json& runtime, const ModelClasses& model_classes,
                        const ScheduleIds& schedule_ids, const Json& channels) {
    const double runtime_analysis_fps = runtime.at("analysis_fps").get<double>();
    const double runtime_evidence_fps = runtime.at("evidence_fps").get<double>();
    const std::string default_model_id =
        runtime.at("inference").at("model_id").get<std::string>();
    const bool baseline_enabled = runtime.at("baseline").at("enabled").get<bool>();

    std::unordered_map<std::string, std::string> seen_camera_ids;
    for (std::size_t i = 0; i < cameras.size(); ++i) {
      const Json& camera = cameras.at(i);
      const std::string camera_path = append_index("/cameras", i);
      const std::string camera_id = camera.at("id").get<std::string>();
      record_unique_id(seen_camera_ids, camera_id, append_path(camera_path, "id"), "camera");

      std::string model_id = default_model_id;
      double analysis_fps = runtime_analysis_fps;
      double evidence_fps = runtime_evidence_fps;
      bool has_fps_override = false;
      if (camera.contains("runtime_overrides")) {
        const std::string overrides_path = append_path(camera_path, "runtime_overrides");
        const Json& overrides = camera.at("runtime_overrides");
        if (overrides.contains("inference") && overrides.at("inference").contains("model_id")) {
          model_id = overrides.at("inference").at("model_id").get<std::string>();
          if (model_classes.find(model_id) == model_classes.end()) {
            report_.add_error(append_path(append_path(overrides_path, "inference"), "model_id"),
                              "unknown_model", "model_id '" + model_id + "' is not defined in models");
          }
        }
        if (overrides.contains("analysis_fps")) {
          analysis_fps = overrides.at("analysis_fps").get<double>();
          has_fps_override = true;
        }
        if (overrides.contains("evidence_fps")) {
          evidence_fps = overrides.at("evidence_fps").get<double>();
          has_fps_override = true;
        }
        if (has_fps_override && evidence_fps < analysis_fps) {
          report_.add_warning(overrides_path, "evidence_fps_below_analysis_fps",
                              "camera effective evidence_fps " + format_double(evidence_fps) +
                                  " is below effective analysis_fps " + format_double(analysis_fps));
        }
      }

      std::unordered_map<std::string, std::string> zone_paths;
      std::unordered_set<std::string> zones_with_direction;
      const Json& zones = camera.at("zones");
      const std::string zones_path = append_path(camera_path, "zones");
      for (std::size_t z = 0; z < zones.size(); ++z) {
        const Json& zone = zones.at(z);
        const std::string zone_path = append_index(zones_path, z);
        const std::string zone_id = zone.at("id").get<std::string>();
        record_unique_id(zone_paths, zone_id, append_path(zone_path, "id"), "zone");
        validate_polygon(zone.at("polygon"), append_path(zone_path, "polygon"));
        if (zone.contains("direction")) {
          zones_with_direction.insert(zone_id);
          validate_direction(zone.at("direction"), append_path(zone_path, "direction"));
        }
      }

      std::unordered_map<std::string, std::string> seen_mask_ids;
      const Json& masks = camera.at("privacy_masks");
      const std::string masks_path = append_path(camera_path, "privacy_masks");
      for (std::size_t m = 0; m < masks.size(); ++m) {
        const Json& mask = masks.at(m);
        const std::string mask_path = append_index(masks_path, m);
        const std::string mask_id = mask.at("id").get<std::string>();
        record_unique_id(seen_mask_ids, mask_id, append_path(mask_path, "id"), "privacy mask");
        validate_polygon(mask.at("polygon"), append_path(mask_path, "polygon"));
      }

      if (camera.contains("homography")) {
        const Json& homography = camera.at("homography");
        const std::string homography_path = append_path(camera_path, "homography");
        const Json& image_points = homography.at("image_points");
        const Json& world_points = homography.at("world_points");
        if (image_points.size() != world_points.size()) {
          report_.add_error(homography_path, "invalid_homography",
                            "image_points and world_points must hold the same number of "
                            "correspondences");
        } else if (image_points.size() < 4) {
          report_.add_error(homography_path, "invalid_homography",
                            "homography requires at least 4 point correspondences");
        } else {
          std::vector<Point> image_vec;
          std::vector<Point> world_vec;
          image_vec.reserve(image_points.size());
          world_vec.reserve(world_points.size());
          bool coordinates_valid = true;
          for (std::size_t k = 0; k < image_points.size(); ++k) {
            const Point image = read_point(image_points.at(k));
            const Point world = read_point(world_points.at(k));
            if (!std::isfinite(image.x) || !std::isfinite(image.y) || image.x < 0.0 ||
                image.x > 1.0 || image.y < 0.0 || image.y > 1.0) {
              report_.add_error(append_index(append_path(homography_path, "image_points"), k),
                                "invalid_homography",
                                "image points must be normalized coordinates in [0,1]");
              coordinates_valid = false;
            }
            if (!std::isfinite(world.x) || !std::isfinite(world.y)) {
              report_.add_error(append_index(append_path(homography_path, "world_points"), k),
                                "invalid_homography", "world points must be finite");
              coordinates_valid = false;
            }
            image_vec.push_back(image);
            world_vec.push_back(world);
          }
          const auto non_collinear = [](const std::vector<Point>& points) {
            if (points.size() < 3) {
              return false;
            }
            std::size_t second = 1;
            while (second < points.size() &&
                   point_distance(points[0], points[second]) <= kGeometryEpsilon) {
              ++second;
            }
            if (second >= points.size()) {
              return false;
            }
            for (std::size_t k = second + 1; k < points.size(); ++k) {
              if (std::abs(cross(points[0], points[second], points[k])) > kGeometryEpsilon) {
                return true;
              }
            }
            return false;
          };
          if (coordinates_valid &&
              (!non_collinear(image_vec) || !non_collinear(world_vec))) {
            report_.add_error(homography_path, "invalid_homography",
                              "homography correspondences are degenerate (collinear points)");
          }
        }
      }

      RuleContext context;
      context.camera_id = camera_id;
      context.model_id = model_id;
      context.analysis_fps = analysis_fps;
      context.baseline_enabled = baseline_enabled;
      const auto model_position = model_classes.find(model_id);
      context.model_classes =
          model_position == model_classes.end() ? nullptr : &model_position->second;
      context.schedule_ids = &schedule_ids;
      context.channels = &channels;
      context.zone_paths = &zone_paths;
      context.zones_with_direction = &zones_with_direction;

      std::unordered_map<std::string, std::string> seen_rule_ids;
      const Json& rules = camera.at("rules");
      const std::string rules_path = append_path(camera_path, "rules");
      for (std::size_t r = 0; r < rules.size(); ++r) {
        validate_rule(rules.at(r), append_index(rules_path, r), seen_rule_ids, context);
      }
    }
  }

  void validate_rule(const Json& rule, const std::string& rule_path,
                     std::unordered_map<std::string, std::string>& seen_rule_ids,
                     const RuleContext& context) {
    const std::string rule_id = rule.at("id").get<std::string>();
    record_unique_id(seen_rule_ids, rule_id, append_path(rule_path, "id"), "rule");
    const std::string type = rule.at("type").get<std::string>();
    const Json& params = rule.at("params");
    const std::string params_path = append_path(rule_path, "params");

    std::vector<std::string> referenced_zone_ids;
    if (rule.contains("zone")) {
      const std::string zone_id = rule.at("zone").get<std::string>();
      referenced_zone_ids.push_back(zone_id);
      if (context.zone_paths->find(zone_id) == context.zone_paths->end()) {
        report_.add_error(append_path(rule_path, "zone"), "unknown_reference",
                          "zone '" + zone_id + "' is not defined on camera '" +
                              context.camera_id + "'");
      }
    }
    if (rule.contains("zones")) {
      const Json& zone_references = rule.at("zones");
      const std::string zones_path = append_path(rule_path, "zones");
      for (std::size_t k = 0; k < zone_references.size(); ++k) {
        const std::string zone_id = zone_references.at(k).get<std::string>();
        referenced_zone_ids.push_back(zone_id);
        if (context.zone_paths->find(zone_id) == context.zone_paths->end()) {
          report_.add_error(append_index(zones_path, k), "unknown_reference",
                            "zone '" + zone_id + "' is not defined on camera '" +
                                context.camera_id + "'");
        }
      }
    }

    if (type == "wrong_direction") {
      bool has_rule_direction = false;
      if (params.contains("direction")) {
        has_rule_direction = true;
        validate_direction(params.at("direction"), append_path(params_path, "direction"));
      }
      bool has_zone_direction = false;
      for (const std::string& zone_id : referenced_zone_ids) {
        if (context.zones_with_direction->find(zone_id) !=
            context.zones_with_direction->end()) {
          has_zone_direction = true;
          break;
        }
      }
      if (!has_rule_direction && !has_zone_direction) {
        report_.add_error(params_path, "invalid_value",
                          "wrong_direction rule requires params.direction or a zone with a "
                          "direction vector");
      }
    } else if (type == "line_crossing") {
      const Json& line = params.at("line");
      if (point_distance(read_point(line.at("a")), read_point(line.at("b"))) <=
          kGeometryEpsilon) {
        report_.add_error(append_path(params_path, "line"), "invalid_value",
                          "line endpoints 'a' and 'b' must be distinct points");
      }
    } else if (type == "baseline_anomaly") {
      if (rule.contains("use_baseline") && !rule.at("use_baseline").get<bool>()) {
        report_.add_error(append_path(rule_path, "use_baseline"), "invalid_value",
                          "baseline_anomaly rules cannot disable use_baseline");
      }
    }

    const std::string schedule_id = rule.at("schedule").get<std::string>();
    if (schedule_id != kAlwaysSchedule &&
        context.schedule_ids->find(schedule_id) == context.schedule_ids->end()) {
      report_.add_error(append_path(rule_path, "schedule"), "unknown_reference",
                        "schedule '" + schedule_id + "' is not defined");
    }

    const Json& notify = rule.at("notify");
    const std::string notify_path = append_path(rule_path, "notify");
    for (std::size_t k = 0; k < notify.size(); ++k) {
      const std::string channel_id = notify.at(k).get<std::string>();
      if (context.channels->find(channel_id) == context.channels->end()) {
        report_.add_error(append_index(notify_path, k), "unknown_reference",
                          "alert channel '" + channel_id + "' is not defined in alert_channels");
      }
    }

    if (context.model_classes != nullptr) {
      const Json& target_classes = rule.at("target_classes");
      const std::string classes_path = append_path(rule_path, "target_classes");
      for (std::size_t k = 0; k < target_classes.size(); ++k) {
        const std::string class_name = target_classes.at(k).get<std::string>();
        if (class_name == "*") {
          continue;  // class-agnostic wildcard: any model class
        }
        if (context.model_classes->find(class_name) == context.model_classes->end()) {
          report_.add_warning(append_index(classes_path, k), "unknown_class",
                              "class '" + class_name + "' is not defined in model '" +
                                  context.model_id + "' class_map");
        }
      }
    }

    const bool uses_baseline =
        type == "baseline_anomaly" ||
        (rule.contains("use_baseline") && rule.at("use_baseline").get<bool>());
    if (!context.baseline_enabled && uses_baseline) {
      report_.add_warning(rule_path, "baseline_disabled",
                          "rule depends on the statistical baseline but runtime.baseline.enabled "
                          "is false");
    }

    if (has_fixed_persistence(type)) {
      const PersistenceProfile profile = effective_persistence(type, rule);
      const double max_hits = profile.window_seconds * context.analysis_fps;
      if (max_hits < static_cast<double>(profile.min_hits)) {
        const std::string persistence_path =
            rule.contains("persistence") ? append_path(rule_path, "persistence") : rule_path;
        report_.add_warning(persistence_path, "persistence_under_sampled",
                            "persistence allows at most " + format_double(max_hits) +
                                " hits per " + format_double(profile.window_seconds) +
                                " s window at " + format_double(context.analysis_fps) +
                                " analysis FPS but min_hits is " +
                                std::to_string(profile.min_hits));
      }
    }
  }

  void validate_polygon(const Json& polygon, const std::string& path) {
    std::vector<Point> points;
    points.reserve(polygon.size());
    for (const Json& item : polygon) {
      points.push_back(read_point(item));
    }
    const std::size_t count = points.size();
    for (std::size_t i = 0; i < count; ++i) {
      if (point_distance(points[i], points[(i + 1) % count]) <= kGeometryEpsilon) {
        report_.add_error(path, "invalid_polygon",
                          "polygon must not contain repeated consecutive vertices");
        return;
      }
    }
    for (std::size_t i = 0; i < count; ++i) {
      for (std::size_t j = i + 1; j < count; ++j) {
        if (j == i + 1 || (i == 0 && j == count - 1)) {
          continue;
        }
        if (segments_intersect(points[i], points[(i + 1) % count], points[j],
                               points[(j + 1) % count])) {
          report_.add_error(path, "invalid_polygon", "polygon must not self-intersect");
          return;
        }
      }
    }
    const double area = polygon_area(points);
    if (!(area > kMinPolygonArea)) {
      report_.add_error(path, "invalid_polygon",
                        "polygon area " + format_double(area) +
                            " must exceed 0.0001 of the frame area");
    }
  }

  void validate_direction(const Json& direction, const std::string& path) {
    if (point_distance(read_point(direction.at("from")), read_point(direction.at("to"))) <=
        kGeometryEpsilon) {
      report_.add_error(path, "invalid_direction",
                        "direction 'from' and 'to' must be distinct points");
    }
  }

  ValidationReport& report_;
};

}  // namespace

std::string_view builtin_schema_text() { return generated::kSiteConfigSchemaJson; }

void ValidationReport::add_error(std::string path, std::string code, std::string message) {
  errors.push_back(ValidationIssue{std::move(path), std::move(code), std::move(message)});
}

void ValidationReport::add_warning(std::string path, std::string code, std::string message) {
  warnings.push_back(ValidationIssue{std::move(path), std::move(code), std::move(message)});
}

nlohmann::ordered_json report_to_json(const ValidationReport& report) {
  auto issues_to_json = [](const std::vector<ValidationIssue>& issues) {
    nlohmann::ordered_json array = nlohmann::ordered_json::array();
    for (const ValidationIssue& issue : issues) {
      nlohmann::ordered_json entry = nlohmann::ordered_json::object();
      entry["path"] = issue.path;
      entry["code"] = issue.code;
      entry["message"] = issue.message;
      array.push_back(std::move(entry));
    }
    return array;
  };
  nlohmann::ordered_json out = nlohmann::ordered_json::object();
  out["ok"] = report.ok();
  out["errors"] = issues_to_json(report.errors);
  out["warnings"] = issues_to_json(report.warnings);
  return out;
}

Result<nlohmann::json> parse_json(std::string_view json_text, std::string_view source_label) {
  try {
    nlohmann::json document = nlohmann::json::parse(json_text.begin(), json_text.end());
    return document;
  } catch (const std::exception& error) {
    return Error{ErrorCode::parse_error, std::string("invalid JSON: ") + error.what(),
                 std::string(source_label)};
  }
}

Result<std::string> read_config_text(const std::filesystem::path& path, std::size_t max_bytes) {
  std::ifstream stream(path, std::ios::binary);
  if (!stream) {
    return Error{ErrorCode::io_error, "failed to open configuration file", path.string()};
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff end = stream.tellg();
  if (end < 0) {
    return Error{ErrorCode::io_error, "failed to determine configuration file size", path.string()};
  }
  if (static_cast<std::size_t>(end) > max_bytes) {
    return Error{ErrorCode::validation_error,
                 "configuration file exceeds maximum size of " + std::to_string(max_bytes) + " bytes",
                 path.string()};
  }
  stream.seekg(0, std::ios::beg);
  std::string text(static_cast<std::size_t>(end), '\0');
  if (!text.empty()) {
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream) {
      return Error{ErrorCode::io_error, "failed to read configuration file", path.string()};
    }
  }
  const bool has_bom = text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
                       static_cast<unsigned char>(text[1]) == 0xBB &&
                       static_cast<unsigned char>(text[2]) == 0xBF;
  if (has_bom) {
    text.erase(0, 3);
  }
  return text;
}

ValidationReport validate_schema(const nlohmann::json& document) {
  ValidationReport report;
  try {
    static const nlohmann::json schema =
        nlohmann::json::parse(builtin_schema_text().begin(), builtin_schema_text().end());
    nlohmann::json_schema::json_validator validator(schema, nlohmann::json_schema::schema_loader{},
                                                    nlohmann::json_schema::default_string_format_check);
    CollectingErrorHandler handler(report);
    validator.validate(document, handler);
  } catch (const std::exception& error) {
    report.add_error("", "schema_error",
                     std::string("schema validation could not complete: ") + error.what());
  }
  return report;
}

ValidationReport validate_semantics(const nlohmann::json& document) {
  ValidationReport report;
  SemanticValidator(report).run(document);
  return report;
}

ValidationReport validate(const nlohmann::json& document) {
  ValidationReport report = validate_schema(document);
  if (report.ok()) {
    SemanticValidator(report).run(document);
  }
  return report;
}

Result<nlohmann::json> parse_and_validate(std::string_view json_text,
                                          std::string_view source_label) {
  Result<nlohmann::json> parsed = parse_json(json_text, source_label);
  if (!parsed) {
    return parsed.error();
  }
  const ValidationReport report = validate(parsed.value());
  if (!report.ok()) {
    std::string message = format_issue(report.errors.front());
    if (report.errors.size() > 1) {
      message += " (+" + std::to_string(report.errors.size() - 1) + " more validation errors)";
    }
    return Error{ErrorCode::validation_error, std::move(message), std::string(source_label)};
  }
  return std::move(parsed.value());
}

Result<nlohmann::json> load_and_validate(const std::filesystem::path& path) {
  Result<std::string> text = read_config_text(path);
  if (!text) {
    return text.error();
  }
  return parse_and_validate(text.value(), path.string());
}

}  // namespace sentinel::core::config
