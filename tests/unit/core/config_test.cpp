#include "core/config.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json-schema.hpp>

#include "core/result.hpp"

namespace {

using nlohmann::json;
using sentinel::core::ErrorCode;
using sentinel::core::config::ValidationIssue;
using sentinel::core::config::ValidationReport;

std::filesystem::path source_root() { return std::filesystem::path(SENTINEL_SOURCE_DIR); }

std::filesystem::path example_path() {
  return source_root() / "configs" / "sentinel.example.json";
}

json parse_literal(std::string_view text) { return json::parse(text.begin(), text.end()); }

const json& example_document() {
  static const json document = [] {
    auto text = sentinel::core::config::read_config_text(example_path());
    if (!text) {
      ADD_FAILURE() << "cannot read example config: " << text.error().describe();
      return json::object();
    }
    auto parsed = sentinel::core::config::parse_json(text.value(), example_path().string());
    if (!parsed) {
      ADD_FAILURE() << "cannot parse example config: " << parsed.error().describe();
      return json::object();
    }
    return parsed.value();
  }();
  return document;
}

json valid_config() { return example_document(); }

std::string dump_report(const ValidationReport& report) {
  return sentinel::core::config::report_to_json(report).dump(2);
}

bool has_error(const ValidationReport& report, std::string_view path, std::string_view code) {
  for (const ValidationIssue& issue : report.errors) {
    if (issue.path == path && issue.code == code) {
      return true;
    }
  }
  return false;
}

bool has_warning(const ValidationReport& report, std::string_view path, std::string_view code) {
  for (const ValidationIssue& issue : report.warnings) {
    if (issue.path == path && issue.code == code) {
      return true;
    }
  }
  return false;
}

void expect_schema_rejects(const json& document, std::string_view path_prefix = {}) {
  const ValidationReport report = sentinel::core::config::validate_schema(document);
  EXPECT_FALSE(report.ok()) << "expected the schema to reject this document";
  if (report.ok() || path_prefix.empty()) {
    return;
  }
  const std::string expected(path_prefix);
  bool found = false;
  for (const ValidationIssue& issue : report.errors) {
    if (issue.path.rfind(expected, 0) == 0) {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found) << "no schema error at path prefix '" << expected << "'; got:\n"
                     << dump_report(report);
}

void expect_schema_accepts(const json& document) {
  const ValidationReport report = sentinel::core::config::validate_schema(document);
  EXPECT_TRUE(report.ok()) << "expected the schema to accept this document; got:\n"
                           << dump_report(report);
}

void expect_error(const json& document, std::string_view path, std::string_view code) {
  const ValidationReport report = sentinel::core::config::validate(document);
  EXPECT_FALSE(report.ok()) << "expected an error " << code << " at " << path;
  EXPECT_TRUE(has_error(report, path, code))
      << "expected error " << code << " at " << path << "; got:\n"
      << dump_report(report);
}

void expect_valid(const json& document) {
  const ValidationReport report = sentinel::core::config::validate(document);
  EXPECT_TRUE(report.ok()) << "expected no errors; got:\n" << dump_report(report);
}

void expect_warning(const json& document, std::string_view path, std::string_view code) {
  const ValidationReport report = sentinel::core::config::validate(document);
  EXPECT_TRUE(report.ok()) << "expected no errors; got:\n" << dump_report(report);
  EXPECT_TRUE(has_warning(report, path, code))
      << "expected warning " << code << " at " << path << "; got:\n"
      << dump_report(report);
}

// Replaces the first rule of the example camera with the supplied rule JSON.
json config_with_first_rule(std::string_view rule_json) {
  json document = valid_config();
  document["cameras"][0]["rules"][0] = parse_literal(rule_json);
  return document;
}

// Replaces the first rule's type + params, keeping the example rule's identity fields.
json config_with_rule_params(std::string_view type, std::string_view params_json) {
  json document = valid_config();
  json& rule = document["cameras"][0]["rules"][0];
  rule["type"] = type;
  rule["params"] = parse_literal(params_json);
  return document;
}

// Writes a temporary file under the build tree and returns its path.
std::filesystem::path write_temp_file(std::string_view name, std::string_view content) {
  const std::filesystem::path path = std::filesystem::temp_directory_path() /
                                     (std::string("sentinel_config_test_") + std::string(name));
  std::ofstream stream(path, std::ios::binary | std::ios::trunc);
  stream.write(content.data(), static_cast<std::streamsize>(content.size()));
  stream.close();
  return path;
}

class TempFile {
 public:
  TempFile(std::string_view name, std::string_view content)
      : path_(write_temp_file(name, content)) {}
  ~TempFile() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace

// ---------------------------------------------------------------------------
// Built-in schema and the bundled example
// ---------------------------------------------------------------------------

TEST(ConfigTest, BuiltinSchemaMatchesSourceAndIsValidDraft7) {
  auto text = sentinel::core::config::read_config_text(
      source_root() / "configs" / "schemas" / "site-config.schema.json");
  ASSERT_TRUE(text.ok()) << text.error().describe();
  const auto to_lf = [](std::string_view raw) {
    std::string normalized;
    normalized.reserve(raw.size());
    for (char c : raw) {
      if (c != '\r') normalized.push_back(c);
    }
    return normalized;
  };
  EXPECT_EQ(to_lf(sentinel::core::config::builtin_schema_text()), to_lf(text.value()));

  const json schema = parse_literal(sentinel::core::config::builtin_schema_text());
  EXPECT_EQ(schema.at("$schema"), "http://json-schema.org/draft-07/schema#");
  EXPECT_EQ(schema.at("properties").at("schema_version").at("const"), "1.0");

  // The schema must itself satisfy the draft-07 meta-schema.
  nlohmann::json_schema::json_validator meta(
      nlohmann::json_schema::draft7_schema_builtin, nullptr,
      [](const std::string& format, const std::string& value) {
        try {
          nlohmann::json_schema::default_string_format_check(format, value);
        } catch (const std::logic_error&) {
          // The bundled checker does not implement every draft-07 format yet.
        }
      });
  EXPECT_NO_THROW(meta.validate(schema));
}

TEST(ConfigTest, ExampleConfigIsValidWithoutWarnings) {
  auto result = sentinel::core::config::load_and_validate(example_path());
  ASSERT_TRUE(result.ok()) << result.error().describe();

  const json& document = result.value();
  EXPECT_EQ(document.at("schema_version"), "1.0");
  EXPECT_EQ(document.at("cameras").at(0).at("id"), "yard_cam_04");

  const ValidationReport report = sentinel::core::config::validate(document);
  EXPECT_TRUE(report.ok()) << dump_report(report);
  EXPECT_TRUE(report.warnings.empty()) << dump_report(report);
  EXPECT_TRUE(sentinel::core::config::validate_semantics(document).ok());
}

TEST(ConfigTest, JsonParseIsStrict) {
  auto malformed = sentinel::core::config::parse_json("{ \"schema_version\": ", "inline.json");
  ASSERT_FALSE(malformed.ok());
  EXPECT_EQ(malformed.error().code, ErrorCode::parse_error);
  EXPECT_EQ(malformed.error().context, "inline.json");
  EXPECT_NE(malformed.error().message.find("invalid JSON"), std::string::npos);

  EXPECT_FALSE(sentinel::core::config::parse_json("{\"a\": 1} trailing").ok());

  auto good = sentinel::core::config::parse_json("{\"a\": 1}");
  ASSERT_TRUE(good.ok());
  EXPECT_EQ(good.value().at("a").get<int>(), 1);
}

TEST(ConfigTest, ParseAndValidateReportsFirstIssue) {
  json document = valid_config();
  document["schema_version"] = "2.0";
  auto result = sentinel::core::config::parse_and_validate(document.dump(), "unit-test.json");
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::validation_error);
  EXPECT_EQ(result.error().context, "unit-test.json");
  EXPECT_NE(result.error().message.find("/schema_version"), std::string::npos)
      << result.error().describe();

  json multiple = valid_config();
  multiple["schema_version"] = "2.0";
  multiple["runtime"]["analysis_fps"] = 99;
  auto result_multi = sentinel::core::config::parse_and_validate(multiple.dump());
  ASSERT_FALSE(result_multi.ok());
  EXPECT_EQ(result_multi.error().code, ErrorCode::validation_error);
  EXPECT_NE(result_multi.error().message.find("more validation errors"), std::string::npos)
      << result_multi.error().describe();
}

TEST(ConfigTest, TextReaderHandlesMissingOversizeBomAndEmptyFiles) {
  const auto missing = sentinel::core::config::read_config_text(
      source_root() / "configs" / "does_not_exist.json");
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.error().code, ErrorCode::io_error);
  EXPECT_NE(missing.error().context.find("does_not_exist.json"), std::string::npos);

  const TempFile oversize("oversize.json", "0123456789abcdef");
  auto too_big = sentinel::core::config::read_config_text(oversize.path(), 8);
  ASSERT_FALSE(too_big.ok());
  EXPECT_EQ(too_big.error().code, ErrorCode::validation_error);
  EXPECT_NE(too_big.error().message.find("maximum size"), std::string::npos);

  const TempFile bom_file("bom.json", "\xEF\xBB\xBF{\"a\": 1}");
  auto bom_text = sentinel::core::config::read_config_text(bom_file.path());
  ASSERT_TRUE(bom_text.ok()) << bom_text.error().describe();
  EXPECT_EQ(bom_text.value(), "{\"a\": 1}");
  auto bom_result = sentinel::core::config::load_and_validate(bom_file.path());
  ASSERT_FALSE(bom_result.ok());
  EXPECT_EQ(bom_result.error().code, ErrorCode::validation_error);

  auto empty = sentinel::core::config::parse_and_validate("");
  ASSERT_FALSE(empty.ok());
  EXPECT_EQ(empty.error().code, ErrorCode::parse_error);
}

TEST(ConfigTest, LoadAndValidateReadsExampleFileWithBom) {
  auto text = sentinel::core::config::read_config_text(example_path());
  ASSERT_TRUE(text.ok()) << text.error().describe();
  std::string with_bom = "\xEF\xBB\xBF";
  with_bom += text.value();
  const TempFile file("example_bom.json", with_bom);
  auto result = sentinel::core::config::load_and_validate(file.path());
  ASSERT_TRUE(result.ok()) << result.error().describe();
  EXPECT_EQ(result.value().at("site").at("name"), "North Logistics Yard");
}

// ---------------------------------------------------------------------------
// Schema validation: top level, site, runtime
// ---------------------------------------------------------------------------

TEST(ConfigTest, SchemaRejectsBadTopLevel) {
  {
    json document = valid_config();
    document["schema_version"] = "2.0";
    expect_schema_rejects(document, "/schema_version");
  }
  {
    json document = valid_config();
    document.erase("retention");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["unknown_section"] = true;
    expect_schema_rejects(document);
  }
  {
    expect_schema_rejects(json::array());
  }
  {
    json document = valid_config();
    document["cameras"][0]["enabeld"] = true;  // typo for "enabled"
    expect_schema_rejects(document);
  }
}

TEST(ConfigTest, SchemaValidatesSiteSection) {
  {
    json document = valid_config();
    document["site"]["locale"] = "e";
    expect_schema_rejects(document, "/site/locale");
  }
  {
    json document = valid_config();
    document["site"]["holidays"].push_back("2027-02-30");
    expect_schema_rejects(document, "/site/holidays/3");
  }
  {
    json document = valid_config();
    document["site"]["holidays"].push_back("2027-01-26");  // duplicate
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["site"]["name"] = "";
    expect_schema_rejects(document, "/site/name");
  }
  {
    json document = valid_config();
    document["site"]["timezone"] = "Asia/ Kolkata";
    expect_schema_rejects(document, "/site/timezone");
  }
  {
    json document = valid_config();
    document["site"]["shifts"][0]["id"] = "x";
    expect_schema_rejects(document, "/site/shifts/0/id");
  }
  {
    json document = valid_config();
    document["site"]["shifts"][0]["start"] = "6:00";
    expect_schema_rejects(document, "/site/shifts/0/start");
  }
  {
    json document = valid_config();
    document.erase("site");  // embedded "." inside site is not allowed for path prefix
    document["site"] = parse_literal(R"({"name":"Yard","timezone":"UTC","locale":"en","holidays":[]})");
    expect_schema_accepts(document);
  }
}

TEST(ConfigTest, SchemaValidatesRuntimeRanges) {
  const std::vector<std::pair<std::string, std::string>> rejections = {
      {R"({"runtime":{"analysis_fps":0}})", "/runtime/analysis_fps"},
      {R"({"runtime":{"analysis_fps":7}})", "/runtime/analysis_fps"},
      {R"({"runtime":{"evidence_fps":11}})", "/runtime/evidence_fps"},
      {R"({"runtime":{"evidence_fps":0.5}})", "/runtime/evidence_fps"},
      {R"({"runtime":{"motion_gate":{"background_alpha":1}}})", "/runtime/motion_gate/background_alpha"},
      {R"({"runtime":{"motion_gate":{"background_alpha":0}}})", "/runtime/motion_gate/background_alpha"},
      {R"({"runtime":{"motion_gate":{"scope":"everything"}}})", "/runtime/motion_gate/scope"},
      {R"({"runtime":{"motion_gate":{"pixel_delta_threshold":256}}})", "/runtime/motion_gate/pixel_delta_threshold"},
      {R"({"runtime":{"guard_ui":{"chime_volume":1.5}}})", "/runtime/guard_ui/chime_volume"},
      {R"({"runtime":{"guard_ui":{"clip_preview_seconds":31}}})", "/runtime/guard_ui/clip_preview_seconds"},
      {R"({"runtime":{"tracker":{"iou_match_threshold":-0.1}}})", "/runtime/tracker/iou_match_threshold"},
      {R"({"runtime":{"tracker":{"trajectory_points":0}}})", "/runtime/tracker/trajectory_points"},
      {R"({"runtime":{"evidence":{"pre_seconds":21}}})", "/runtime/evidence/pre_seconds"},
      {R"({"runtime":{"evidence":{"post_seconds":0}}})", "/runtime/evidence/post_seconds"},
      {R"({"runtime":{"evidence":{"max_clip_seconds":61}}})", "/runtime/evidence/max_clip_seconds"},
      {R"({"runtime":{"evidence":{"jpeg_quality":101}}})", "/runtime/evidence/jpeg_quality"},
      {R"({"runtime":{"baseline":{"z_threshold":1.5}}})", "/runtime/baseline/z_threshold"},
      {R"({"runtime":{"baseline":{"bucket_minutes":0}}})", "/runtime/baseline/bucket_minutes"},
      {R"({"runtime":{"inference":{"workers":0}}})", "/runtime/inference/workers"},
      {R"({"runtime":{"inference":{"confidence_threshold":{"default":1.2}}}})", "/runtime/inference/confidence_threshold/default"},
      {R"({"runtime":{"inference":{"min_box_width_norm":{"default":-0.1}}}})", "/runtime/inference/min_box_width_norm/default"},
  };
  for (const auto& [patch, path] : rejections) {
    json document = valid_config();
    document.update(parse_literal(patch), /*merge_objects=*/true);
    expect_schema_rejects(document, path);
  }
  {
    json document = valid_config();
    document["runtime"]["inference"]["confidence_threshold"] = parse_literal(R"({"person": 0.4})");
    expect_schema_rejects(document, "/runtime/inference/confidence_threshold");
  }
}

TEST(ConfigTest, SchemaRejectsMissingRuntimeParts) {
  {
    json document = valid_config();
    document["runtime"].erase("motion_gate");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["runtime"].erase("inference");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["runtime"].erase("baseline");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["runtime"]["inference"].erase("model_id");
    expect_schema_rejects(document, "/runtime/inference");
  }
  {
    json document = valid_config();
    document["runtime"]["motion_gate"].erase("enabled");
    expect_schema_rejects(document, "/runtime/motion_gate");
  }
  {
    json document = valid_config();
    document["runtime"].erase("guard_ui");  // optional (Guard Co-Pilot defaults)
    expect_schema_accepts(document);
  }
}

// ---------------------------------------------------------------------------
// Schema validation: models, cameras, zones, polygons
// ---------------------------------------------------------------------------

TEST(ConfigTest, SchemaValidatesModels) {
  const std::vector<std::pair<std::string, std::string>> rejections = {
      {R"({"sha256":"REPLACE_WITH_ACTUAL_SHA256"})", "/models/dfine_nano_coco_v1/sha256"},
      {R"({"family":"D-FINE"})", "/models/dfine_nano_coco_v1/family"},
      {R"({"input_size":[640]})", "/models/dfine_nano_coco_v1/input_size"},
      {R"({"input_size":[16,16]})", "/models/dfine_nano_coco_v1/input_size/0"},
      {R"({"normalization":"scale_0_2"})", "/models/dfine_nano_coco_v1/normalization"},
      {R"({"color_order":"RGB"})", "/models/dfine_nano_coco_v1/color_order"},
      {R"({"layout":"ntchw"})", "/models/dfine_nano_coco_v1/layout"},
      {R"({"dtype":"float64"})", "/models/dfine_nano_coco_v1/dtype"},
      {R"({"class_map":{"person":"person"}})", "/models/dfine_nano_coco_v1/class_map"},
      {R"({"class_map":{"0":""}})", "/models/dfine_nano_coco_v1/class_map/0"},
  };
  for (const auto& [patch, path] : rejections) {
    json document = valid_config();
    document["models"]["dfine_nano_coco_v1"].update(parse_literal(patch), /*merge_objects=*/true);
    expect_schema_rejects(document, path);
  }
  {
    json document = valid_config();
    document["models"]["dfine_nano_coco_v1"]["class_map"] = json::object();
    expect_schema_rejects(document, "/models/dfine_nano_coco_v1/class_map");
  }
  {
    json document = valid_config();
    document["models"]["Bad Model"] = document["models"]["dfine_nano_coco_v1"];
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["models"]["dfine_nano_coco_v1"].erase("class_map");
    expect_schema_rejects(document);
  }
}

TEST(ConfigTest, SchemaValidatesCameraAndStream) {
  {
    json document = valid_config();
    document["cameras"][0]["id"] = "Yard Cam 04";
    expect_schema_rejects(document, "/cameras/0/id");
  }
  {
    json document = valid_config();
    document["cameras"][0]["stream"].erase("url_env");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["stream"]["url"] = "rtsp://user:pw@10.0.0.5/sub";
    expect_schema_rejects(document);  // both url_env and url -> oneOf fails
  }
  {
    json document = valid_config();
    json& stream = document["cameras"][0]["stream"];
    stream.erase("url_env");
    stream["url"] = "rtsp://10.0.0.5:554/stream1";
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["stream"]["transport"] = "http";
    expect_schema_rejects(document, "/cameras/0/stream/transport");
  }
  {
    json document = valid_config();
    document["cameras"][0]["stream"]["analysis_width"] = 100;
    expect_schema_rejects(document, "/cameras/0/stream/analysis_width");
  }
  {
    json document = valid_config();
    document["cameras"][0]["stream"]["reconnect_backoff_seconds"] = json::array();
    expect_schema_rejects(document, "/cameras/0/stream/reconnect_backoff_seconds");
  }
  {
    json document = valid_config();
    document["cameras"][0]["runtime_overrides"]["analysis_fps"] = 0;
    expect_schema_rejects(document, "/cameras/0/runtime_overrides/analysis_fps");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["priority"] = 1;
    expect_schema_rejects(document);
  }
}

TEST(ConfigTest, SchemaValidatesZonesMasksAndHomography) {
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.9,0.9]])");
    expect_schema_rejects(document, "/cameras/0/zones/0/polygon");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"][0][0] = 1.2;
    expect_schema_rejects(document, "/cameras/0/zones/0/polygon/0/0");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["color"] = "red";
    expect_schema_rejects(document, "/cameras/0/zones/0/color");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["severity_hint"] = "severe";
    expect_schema_rejects(document, "/cameras/0/zones/0/severity_hint");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][1]["direction"]["from"] = parse_literal("[0.5]");
    expect_schema_rejects(document, "/cameras/0/zones/1/direction/from");
  }
  {
    json document = valid_config();
    document["cameras"][0]["privacy_masks"][0].erase("exclude_from_analysis");
    expect_schema_rejects(document, "/cameras/0/privacy_masks/0");
  }
  {
    json document = valid_config();
    document["cameras"][0]["privacy_masks"][0]["polygon"] =
        parse_literal(R"([[0.0,0.0],[0.1,0.1],[0.1,0.0],[0.0,0.1]])");  // schema-valid shape
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["homography"] = parse_literal(R"({
      "image_points": [[0.1,0.1],[0.9,0.1],[0.9,0.9]],
      "world_points": [[0,0],[10,0],[10,10],[0,10]]
    })");
    expect_schema_rejects(document, "/cameras/0/homography/image_points");
  }
  {
    json document = valid_config();
    document["cameras"][0]["homography"] = parse_literal(R"({
      "image_points": [[0.1,0.1],[0.9,0.1],[0.9,0.9],[0.1,0.9]],
      "world_points": [[0,0],[10,0],[10,10],[0,10]]
    })");
    expect_schema_accepts(document);
  }
}

// ---------------------------------------------------------------------------
// Schema validation: rules and type-specific params
// ---------------------------------------------------------------------------

TEST(ConfigTest, SchemaValidatesRuleFields) {
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["type"] = "intruder";
    expect_schema_rejects(document, "/cameras/0/rules/0/type");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0].erase("severity");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["severity"] = "urgent";
    expect_schema_rejects(document, "/cameras/0/rules/0/severity");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["target_classes"] = json::array();
    expect_schema_rejects(document, "/cameras/0/rules/0/target_classes");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["target_classes"] = json::array({"person", "person"});
    expect_schema_rejects(document, "/cameras/0/rules/0/target_classes");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["enabled"] = "true";
    expect_schema_rejects(document, "/cameras/0/rules/0/enabled");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["min_score"] = 1.5;
    expect_schema_rejects(document, "/cameras/0/rules/0/min_score");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["max_alerts_per_hour"] = 0;
    expect_schema_rejects(document, "/cameras/0/rules/0/max_alerts_per_hour");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["escalate_after_seconds"] = 0;
    expect_schema_rejects(document, "/cameras/0/rules/0/escalate_after_seconds");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["params"] = json::array();
    expect_schema_rejects(document, "/cameras/0/rules/0/params");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["persistence"]["min_hits"] = 0;
    expect_schema_rejects(document, "/cameras/0/rules/0/persistence/min_hits");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["persistence"]["window_seconds"] = 0;
    expect_schema_rejects(document, "/cameras/0/rules/0/persistence/window_seconds");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["cooldown"]["scope"] = "camera";
    expect_schema_rejects(document, "/cameras/0/rules/0/cooldown/scope");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["notify"] = json::array({"telegram_security", 5});
    expect_schema_rejects(document, "/cameras/0/rules/0/notify");
  }
}

TEST(ConfigTest, SchemaValidatesRuleZoneTargeting) {
  {
    json document = valid_config();
    json& rule = document["cameras"][0]["rules"][0];
    rule["zone"] = "loading_bay_2";
    expect_schema_rejects(document);  // both zone and zones
  }
  {
    json document = valid_config();
    json& rule = document["cameras"][0]["rules"][0];
    rule.erase("zones");
    expect_schema_rejects(document);  // neither zone nor zones
  }
  {
    json document = valid_config();
    json& rule = document["cameras"][0]["rules"][0];
    rule.erase("zones");
    rule["zone"] = "loading_bay_2";
    expect_schema_accepts(document);
  }
  {
    // line_crossing does not require a zone.
    json document = config_with_first_rule(R"({
      "id": "r_line", "name": "Gate line", "type": "line_crossing", "enabled": true,
      "severity": "medium", "target_classes": ["person"], "schedule": "always",
      "params": {"line": {"a": [0.5, 0.4], "b": [0.5, 0.9]}, "direction": "a_to_b"},
      "notify": []
    })");
    expect_schema_accepts(document);
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_line", "name": "Gate line", "type": "line_crossing", "enabled": true,
      "severity": "medium", "target_classes": ["person"], "schedule": "always",
      "zone": "gate_lane_in", "zones": ["gate_lane_in"],
      "params": {"line": {"a": [0.5, 0.4], "b": [0.5, 0.9]}},
      "notify": []
    })");
    expect_schema_rejects(document);  // both zone and zones on line_crossing
  }
}

TEST(ConfigTest, SchemaValidatesRuleParamsPerType) {
  // zone_presence
  expect_schema_rejects(config_with_rule_params("zone_presence", R"({"max_count": 3})"),
                        "/cameras/0/rules/0/params");
  expect_schema_rejects(config_with_rule_params("zone_presence", R"({"min_dwell_seconds": -1})"),
                        "/cameras/0/rules/0/params/min_dwell_seconds");
  expect_schema_rejects(config_with_rule_params("zone_presence", R"({"min_dwell_seconds": 3601})"),
                        "/cameras/0/rules/0/params/min_dwell_seconds");
  expect_schema_rejects(config_with_rule_params("zone_presence", R"({"anchor_mode": "box"})"),
                        "/cameras/0/rules/0/params/anchor_mode");
  expect_schema_accepts(config_with_rule_params("zone_presence", R"({"anchor_mode": "anchor"})"));

  // loitering
  expect_schema_rejects(config_with_rule_params("loitering", R"({"max_radius_norm": 0})"),
                        "/cameras/0/rules/0/params/max_radius_norm");
  expect_schema_accepts(config_with_rule_params(
      "loitering", R"({"min_dwell_seconds": 60, "max_radius_norm": 0.08})"));

  // stationary
  expect_schema_rejects(config_with_rule_params("stationary", R"({"min_speed_samples": 0})"),
                        "/cameras/0/rules/0/params/min_speed_samples");
  expect_schema_accepts(config_with_rule_params(
      "stationary", R"({"max_speed_norm": 0.008, "allow_track_break_continuation": false})"));

  // wrong_direction
  expect_schema_rejects(config_with_rule_params("wrong_direction", R"({"tolerance_deg": 181})"),
                        "/cameras/0/rules/0/params/tolerance_deg");
  expect_schema_accepts(config_with_rule_params(
      "wrong_direction", R"({"tolerance_deg": 30, "min_distance_norm": 0.02})"));

  // proximity
  expect_schema_rejects(config_with_rule_params("proximity", R"({"max_distance_norm": 0.06})"),
                        "/cameras/0/rules/0/params");
  expect_schema_rejects(config_with_rule_params("proximity", R"({"paired_classes": []})"),
                        "/cameras/0/rules/0/params/paired_classes");
  expect_schema_rejects(config_with_rule_params("proximity", R"({"class_b": 5})"),
                        "/cameras/0/rules/0/params/class_b");
  expect_schema_accepts(config_with_rule_params(
      "proximity", R"({"paired_classes": ["truck"], "max_distance_norm": 0.06})"));
  expect_schema_accepts(config_with_rule_params(
      "proximity", R"({"class_a": "person", "class_b": ["truck", "car"]})"));

  // crowding
  expect_schema_rejects(config_with_rule_params("crowding", R"({})"),
                        "/cameras/0/rules/0/params");
  expect_schema_rejects(config_with_rule_params("crowding", R"({"max_count": 0})"),
                        "/cameras/0/rules/0/params/max_count");
  expect_schema_accepts(config_with_rule_params(
      "crowding", R"({"max_count": 4, "min_dwell_seconds": 5})"));

  // line_crossing
  expect_schema_rejects(config_with_rule_params("line_crossing", R"({})"),
                        "/cameras/0/rules/0/params");
  expect_schema_rejects(config_with_rule_params("line_crossing", R"({"line": {"a": [0.1, 0.5]}})"),
                        "/cameras/0/rules/0/params/line");
  expect_schema_rejects(config_with_rule_params(
                            "line_crossing",
                            R"({"line": {"a": [0.1, 0.5], "b": [0.9, 0.5]}, "direction": "left"})"),
                        "/cameras/0/rules/0/params/direction");
  expect_schema_accepts(config_with_rule_params(
      "line_crossing",
      R"({"line": {"a": [0.1, 0.5], "b": [0.9, 0.5]}, "direction": "any", "count_only": true})"));

  // baseline_anomaly
  expect_schema_rejects(config_with_rule_params("baseline_anomaly", R"({})"),
                        "/cameras/0/rules/0/params");
  expect_schema_rejects(config_with_rule_params("baseline_anomaly", R"({"metric": "weird"})"),
                        "/cameras/0/rules/0/params/metric");
  expect_schema_rejects(config_with_rule_params("baseline_anomaly",
                                                R"({"metric": "count", "z_threshold": 1.5})"),
                        "/cameras/0/rules/0/params/z_threshold");
  expect_schema_rejects(config_with_rule_params(
                            "baseline_anomaly",
                            R"({"metric": "count", "min_absolute_delta": {"foo": 1}})"),
                        "/cameras/0/rules/0/params/min_absolute_delta");
  expect_schema_accepts(config_with_rule_params("baseline_anomaly", R"({"metric": "dwell"})"));
  expect_schema_accepts(config_with_rule_params(
      "baseline_anomaly", R"({"metric": "count", "z_threshold": 4.0, "min_absolute_delta": 3})"));
  expect_schema_accepts(config_with_rule_params(
      "baseline_anomaly",
      R"({"metric": "any", "min_absolute_delta": {"count": 1, "dwell": 15, "speed": 0.01}})"));
}

TEST(ConfigTest, RuleAcceptsWildcardClassesAndMaxEventSeconds) {
  json document = valid_config();
  document["cameras"][0]["rules"][0]["target_classes"] = json::array({"*"});
  document["cameras"][0]["rules"][0]["max_event_seconds"] = 10;
  expect_valid(document);
  document["cameras"][0]["rules"][0]["max_event_seconds"] = -1;
  expect_schema_rejects(document, "/cameras/0/rules/0/max_event_seconds");
}

TEST(ConfigTest, SchemaAcceptsReservedRuleTypes) {
  for (const char* type : {"abandoned_object", "absence", "tailgating"}) {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["type"] = type;
    document["cameras"][0]["rules"][0]["params"] = parse_literal(R"({"reserved_knob": true})");
    expect_schema_accepts(document);
  }
}

TEST(ConfigTest, SchemaValidatesOptionalVerificationSection) {  {
    json document = valid_config();
    document["verification"] = parse_literal(
        R"({"mode":"async","endpoint_url_env":"VLM_URL","max_per_day":10})");
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["verification"] = parse_literal(R"({"mode":"off"})");
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["verification"] = parse_literal(R"({"mode":"always"})");
    expect_schema_rejects(document, "/verification/mode");
  }
  {
    json document = valid_config();
    document["verification"] = parse_literal(R"({"mode":"async","max_per_day":-1})");
    expect_schema_rejects(document, "/verification/max_per_day");
  }
  {
    json document = valid_config();
    document["verification"] = parse_literal(R"({"mode":"async","endpoint_url":"ftp://x"})");
    expect_schema_rejects(document, "/verification/endpoint_url");
  }
}

// ---------------------------------------------------------------------------
// Schema validation: schedules, channels, retention
// ---------------------------------------------------------------------------

TEST(ConfigTest, SchemaValidatesSchedules) {
  {
    json document = valid_config();
    document["schedules"][0].erase("days");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["schedules"][0].erase("windows");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["schedules"][0]["days"] = json::array();
    expect_schema_rejects(document, "/schedules/0/days");
  }
  {
    json document = valid_config();
    document["schedules"][0]["windows"] = json::array();
    expect_schema_rejects(document, "/schedules/0/windows");
  }
  {
    json document = valid_config();
    document["schedules"][0]["windows"][0]["start"] = "24:00";
    expect_schema_rejects(document, "/schedules/0/windows/0/start");
  }
  {
    json document = valid_config();
    document["schedules"][0]["days"] = json::array({"funday"});
    expect_schema_rejects(document, "/schedules/0/days/0");
  }
  {
    json document = valid_config();
    document["schedules"][0]["exclude_dates"] = json::array({"2027-02-30"});
    expect_schema_rejects(document, "/schedules/0/exclude_dates/0");
  }
  {
    json document = valid_config();
    document["schedules"][0]["timezone"] = "bad zone!";
    expect_schema_rejects(document, "/schedules/0/timezone");
  }
  {
    json document = valid_config();
    document["schedules"][0]["calendar"] = "other_calendar";
    expect_schema_rejects(document, "/schedules/0/calendar");
  }
  {
    // full_day allows omitting days and windows.
    json document = valid_config();
    json& schedule = document["schedules"][0];
    schedule.erase("days");
    schedule.erase("windows");
    schedule["full_day"] = true;
    expect_schema_accepts(document);
  }
}

TEST(ConfigTest, SchemaValidatesAlertChannels) {
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["telegram_security"];
    channel["bot_token_secret"] = "telegram_bot_token";
    expect_schema_rejects(document);  // both bot_token_env and bot_token_secret
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["telegram_security"];
    channel.erase("bot_token_env");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["telegram_security"];
    channel.erase("chat_id_env");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["telegram_security"];
    channel.erase("chat_id_env");
    channel["chat_id"] = -1001234567890;
    channel["bot_token_secret"] = "telegram_bot_token";
    channel.erase("bot_token_env");
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"]["bot_token_env"] = "lower-case env";
    expect_schema_rejects(document, "/alert_channels/telegram_security/bot_token_env");
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"]["quiet_hours_schedule"] = "night_22_0530";
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"].erase("type");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["email_ops"] = parse_literal(R"({"type": "email"})");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["Bad Channel"] = document["alert_channels"]["webhook_erp"];
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["webhook_erp"].erase("secret_env");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["webhook_erp"];
    channel.erase("secret_env");
    channel["secret"] = "shared-secret";
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["webhook_erp"];
    channel["url"] = "https://example.com/hook";
    expect_schema_rejects(document);  // both url_env and url
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["webhook_erp"];
    channel.erase("url_env");
    channel["url"] = "ftp://example.com/hook";
    expect_schema_rejects(document, "/alert_channels/webhook_erp/url");
  }
  {
    json document = valid_config();
    json& channel = document["alert_channels"]["webhook_erp"];
    channel.erase("url_env");
    channel["url"] = "https://example.com/hook";
    channel["headers"] = parse_literal(R"({"X-Integration": "safe-sentinel"})");
    channel["public_base_url"] = "https://sentinel.example.com";
    expect_schema_accepts(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["webhook_erp"]["headers"] =
        parse_literal(R"({"Bad Header": "x"})");
    expect_schema_rejects(document);
  }
  {
    json document = valid_config();
    document["alert_channels"]["webhook_erp"]["include_snapshot_base64"] = "no";
    expect_schema_rejects(document,
                          "/alert_channels/webhook_erp/include_snapshot_base64");
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"]["max_attempts"] = 21;
    expect_schema_rejects(document, "/alert_channels/telegram_security/max_attempts");
  }
}

TEST(ConfigTest, SchemaValidatesRetention) {
  {
    json document = valid_config();
    document["retention"]["events_days"] = 0;
    expect_schema_rejects(document, "/retention/events_days");
  }
  {
    json document = valid_config();
    document["retention"]["audit_days"] = 30;
    expect_schema_rejects(document, "/retention/audit_days");
  }
  {
    json document = valid_config();
    document["retention"]["baseline_days"] = 3;
    expect_schema_rejects(document, "/retention/baseline_days");
  }
  {
    json document = valid_config();
    document["retention"].erase("logs_days");
    expect_schema_rejects(document);
  }
}

// ---------------------------------------------------------------------------
// Semantic validation
// ---------------------------------------------------------------------------

TEST(ConfigTest, SemanticDuplicatesIds) {
  {
    json document = valid_config();
    document["cameras"].push_back(document["cameras"][0]);
    expect_error(document, "/cameras/1/id", "duplicate_id");
  }
  {
    json document = valid_config();
    document["schedules"].push_back(document["schedules"][0]);
    expect_error(document, "/schedules/1/id", "duplicate_id");
  }
  {
    json document = valid_config();
    document["site"]["shifts"][1]["id"] = "day";
    expect_error(document, "/site/shifts/1/id", "duplicate_id");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][1]["id"] = "loading_bay_2";
    expect_error(document, "/cameras/0/zones/1/id", "duplicate_id");
  }
  {
    json document = valid_config();
    document["cameras"][0]["privacy_masks"].push_back(
        document["cameras"][0]["privacy_masks"][0]);
    expect_error(document, "/cameras/0/privacy_masks/1/id", "duplicate_id");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][1]["id"] = "r_after_hours_bay2";
    expect_error(document, "/cameras/0/rules/1/id", "duplicate_id");
  }
  {
    // Rule ids are scoped per camera, so the same id on another camera is fine.
    json second_camera = valid_config()["cameras"][0];
    second_camera["id"] = "yard_cam_05";
    second_camera["name"] = "Gate 3";
    json document = valid_config();
    document["cameras"].push_back(std::move(second_camera));
    expect_valid(document);
  }
}

TEST(ConfigTest, SemanticReservedScheduleIdAndWindows) {
  {
    json document = valid_config();
    document["schedules"].push_back(parse_literal(R"({
      "id": "always", "timezone": "UTC",
      "days": ["mon"], "windows": [{"start": "00:00", "end": "01:00"}]
    })"));
    expect_error(document, "/schedules/1/id", "reserved_id");
  }
  {
    json document = valid_config();
    document["schedules"][0]["windows"][0]["end"] = "22:00";
    expect_error(document, "/schedules/0/windows/0/end", "invalid_schedule");
  }
  {
    // full_day schedules may use equal start/end (a 24-hour window).
    json document = valid_config();
    json& schedule = document["schedules"][0];
    schedule["windows"][0]["end"] = "22:00";
    schedule["full_day"] = true;
    expect_valid(document);
  }
  {
    json document = valid_config();
    json& schedule = document["schedules"][0];
    schedule.erase("days");
    schedule.erase("windows");
    schedule["full_day"] = true;
    expect_valid(document);
  }
}

TEST(ConfigTest, SemanticShiftsOverlapGapAndFullDay) {
  {
    json document = valid_config();
    document["site"]["shifts"][1] = parse_literal(
        R"({"id": "night", "name": "Night Shift", "start": "05:00", "end": "07:00"})");
    expect_error(document, "/site/shifts/1", "invalid_shift");
  }
  {
    json document = valid_config();
    document["site"]["shifts"][1] = parse_literal(
        R"({"id": "night", "name": "Night Shift", "start": "18:00", "end": "05:00"})");
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_TRUE(report.ok()) << dump_report(report);
    EXPECT_TRUE(has_warning(report, "/site/shifts", "shift_coverage_gap"))
        << dump_report(report);
    bool mentions_gap = false;
    for (const ValidationIssue& issue : report.warnings) {
      if (issue.code == "shift_coverage_gap" &&
          issue.message.find("60 minutes") != std::string::npos) {
        mentions_gap = true;
      }
    }
    EXPECT_TRUE(mentions_gap);
  }
  {
    json document = valid_config();
    document["site"]["shifts"] = parse_literal(R"([
      {"id": "all_day", "name": "All Day", "start": "00:00", "end": "00:00"}
    ])");
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_TRUE(report.ok()) << dump_report(report);
    EXPECT_TRUE(report.warnings.empty()) << dump_report(report);
  }
  {
    json document = valid_config();
    document["site"]["shifts"] = json::array();
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_TRUE(report.ok()) << dump_report(report);
    EXPECT_TRUE(report.warnings.empty()) << dump_report(report);
  }
}

TEST(ConfigTest, SemanticCrossReferences) {
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["zones"] = json::array({"nowhere"});
    expect_error(document, "/cameras/0/rules/0/zones/0", "unknown_reference");
  }
  {
    json document = valid_config();
    json& rule = document["cameras"][0]["rules"][0];
    rule.erase("zones");
    rule["zone"] = "ghost_zone";
    expect_error(document, "/cameras/0/rules/0/zone", "unknown_reference");
  }
  {
    json document = valid_config();
    json& rule = document["cameras"][0]["rules"][0];
    rule.erase("zones");
    rule["zone"] = "loading_bay_2";
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["schedule"] = "missing_schedule";
    expect_error(document, "/cameras/0/rules/0/schedule", "unknown_reference");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["notify"][1] = "slack";
    expect_error(document, "/cameras/0/rules/0/notify/1", "unknown_reference");
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"]["quiet_hours_schedule"] = "ghost";
    expect_error(document, "/alert_channels/telegram_security/quiet_hours_schedule",
                 "unknown_reference");
  }
  {
    json document = valid_config();
    document["alert_channels"]["telegram_security"]["quiet_hours_schedule"] = "night_22_0530";
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["runtime"]["inference"]["model_id"] = "ghost_model";
    expect_error(document, "/runtime/inference/model_id", "unknown_model");
  }
  {
    json document = valid_config();
    document["cameras"][0]["runtime_overrides"]["inference"] =
        parse_literal(R"({"model_id": "ghost_model"})");
    expect_error(document, "/cameras/0/runtime_overrides/inference/model_id", "unknown_model");
  }
  {
    json document = valid_config();
    document["cameras"][0]["runtime_overrides"]["inference"] =
        parse_literal(R"({"model_id": "dfine_nano_coco_v1"})");
    expect_valid(document);
  }
}

TEST(ConfigTest, SemanticWarnsOnUnknownClass) {
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["target_classes"] = json::array({"forklift"});
    expect_warning(document, "/cameras/0/rules/0/target_classes/0", "unknown_class");
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][1]["target_classes"] = json::array({"truck", "hovercraft"});
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_TRUE(report.ok()) << dump_report(report);
    EXPECT_TRUE(has_warning(report, "/cameras/0/rules/1/target_classes/1", "unknown_class"))
        << dump_report(report);
    for (const ValidationIssue& issue : report.warnings) {
      if (issue.code == "unknown_class") {
        EXPECT_NE(issue.message.find("dfine_nano_coco_v1"), std::string::npos);
      }
    }
  }
}

TEST(ConfigTest, SemanticPolygonGeometry) {
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.9,0.9],[0.9,0.1],[0.1,0.9]])");  // bow-tie
    expect_error(document, "/cameras/0/zones/0/polygon", "invalid_polygon");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.5,0.1],[0.9,0.1]])");  // collinear, zero area
    expect_error(document, "/cameras/0/zones/0/polygon", "invalid_polygon");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.105,0.1],[0.105,0.105],[0.1,0.105]])");  // too small
    expect_error(document, "/cameras/0/zones/0/polygon", "invalid_polygon");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.1,0.1],[0.9,0.1],[0.9,0.9]])");  // repeated vertex
    expect_error(document, "/cameras/0/zones/0/polygon", "invalid_polygon");
  }
  {
    json document = valid_config();
    document["cameras"][0]["privacy_masks"][0]["polygon"] =
        parse_literal(R"([[0.1,0.1],[0.9,0.9],[0.9,0.1],[0.1,0.9]])");
    expect_error(document, "/cameras/0/privacy_masks/0/polygon", "invalid_polygon");
  }
}

TEST(ConfigTest, SemanticDirectionsAndHomography) {
  {
    json document = valid_config();
    document["cameras"][0]["zones"][1]["direction"] = parse_literal(
        R"({"from": [0.5, 0.5], "to": [0.5, 0.5], "tolerance_deg": 30})");
    expect_error(document, "/cameras/0/zones/1/direction", "invalid_direction");
  }
  {
    json document = valid_config();
    json& params = document["cameras"][0]["rules"][2]["params"];
    params["direction"] = parse_literal(R"({"from": [0.5, 0.5], "to": [0.5, 0.5]})");
    expect_error(document, "/cameras/0/rules/2/params/direction", "invalid_direction");
  }
  {
    json document = valid_config();
    document["cameras"][0]["homography"] = parse_literal(R"({
      "image_points": [[0.1,0.1],[0.9,0.1],[0.9,0.9],[0.1,0.9],[0.5,0.5]],
      "world_points": [[0,0],[10,0],[10,10],[0,10]]
    })");
    expect_error(document, "/cameras/0/homography", "invalid_homography");
  }
  {
    json document = valid_config();
    document["cameras"][0]["homography"] = parse_literal(R"({
      "image_points": [[0.1,0.1],[0.9,0.1],[0.9,0.9],[0.1,0.9]],
      "world_points": [[0,0],[10,0],[10,10],[0,10]]
    })");
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["homography"] = parse_literal(R"({
      "image_points": [[0.1,0.1],[0.2,0.2],[0.3,0.3],[0.4,0.4]],
      "world_points": [[0,0],[10,0],[10,10],[0,10]]
    })");
    expect_error(document, "/cameras/0/homography", "invalid_homography");
  }
}

TEST(ConfigTest, SemanticWrongDirectionNeedsDirectionSource) {
  {
    json document = valid_config();
    document["cameras"][0]["zones"][1].erase("direction");
    expect_error(document, "/cameras/0/rules/2/params", "invalid_value");
  }
  {
    json document = valid_config();
    document["cameras"][0]["zones"][1].erase("direction");
    document["cameras"][0]["rules"][2]["params"]["direction"] =
        parse_literal(R"({"from": [0.7, 0.85], "to": [0.7, 0.5]})");
    expect_valid(document);
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][2]["params"]["direction"] =
        parse_literal(R"({"from": [0.7, 0.85], "to": [0.7, 0.5], "tolerance_deg": 45})");
    expect_valid(document);
  }
}

TEST(ConfigTest, SemanticLineCrossingBaselineAndOtherRules) {
  const std::string_view base_fields = R"("enabled": true, "severity": "medium",
      "target_classes": ["person"], "schedule": "always")";
  (void)base_fields;
  {
    json document = config_with_first_rule(R"({
      "id": "r_line", "name": "Gate line", "type": "line_crossing", "enabled": true,
      "severity": "medium", "target_classes": ["person"], "schedule": "always",
      "params": {"line": {"a": [0.5, 0.5], "b": [0.5, 0.5]}, "direction": "a_to_b"},
      "notify": []
    })");
    expect_error(document, "/cameras/0/rules/0/params/line", "invalid_value");
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_line", "name": "Gate line", "type": "line_crossing", "enabled": true,
      "severity": "medium", "target_classes": ["person"], "schedule": "always",
      "zones": ["gate_lane_in"],
      "params": {"line": {"a": [0.5, 0.4], "b": [0.5, 0.9]}, "direction": "b_to_a"},
      "persistence": {"min_hits": 1, "window_seconds": 1.0, "release_seconds": 0.5},
      "notify": []
    })");
    expect_valid(document);
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_baseline", "name": "Odd traffic", "type": "baseline_anomaly", "enabled": true,
      "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
      "schedule": "always", "params": {"metric": "count"}, "notify": []
    })");
    expect_valid(document);
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_baseline", "name": "Odd traffic", "type": "baseline_anomaly", "enabled": true,
      "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
      "schedule": "always", "params": {"metric": "count"}, "use_baseline": false, "notify": []
    })");
    expect_error(document, "/cameras/0/rules/0/use_baseline", "invalid_value");
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_baseline", "name": "Odd traffic", "type": "baseline_anomaly", "enabled": true,
      "severity": "low", "zones": ["loading_bay_2"], "target_classes": ["person"],
      "schedule": "always", "params": {"metric": "count"}, "notify": []
    })");
    document["runtime"]["baseline"]["enabled"] = false;
    expect_warning(document, "/cameras/0/rules/0", "baseline_disabled");
  }
  {
    json document = valid_config();
    document["runtime"]["baseline"]["enabled"] = false;
    document["cameras"][0]["rules"][0]["use_baseline"] = true;
    expect_warning(document, "/cameras/0/rules/0", "baseline_disabled");
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_crowd", "name": "Crowded bay", "type": "crowding", "enabled": true,
      "severity": "medium", "zones": ["loading_bay_2"], "target_classes": ["person"],
      "schedule": "always", "params": {"max_count": 4}, "notify": []
    })");
    expect_valid(document);
  }
  {
    json document = config_with_first_rule(R"({
      "id": "r_prox", "name": "Person near truck", "type": "proximity", "enabled": true,
      "severity": "high", "zones": ["loading_bay_2"], "target_classes": ["person"],
      "schedule": "always", "params": {"paired_classes": ["truck"]}, "notify": []
    })");
    expect_valid(document);
  }
}

TEST(ConfigTest, SemanticPersistenceSamplingWarning) {
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["persistence"] = parse_literal(
        R"({"min_hits": 10, "window_seconds": 1.0, "release_seconds": 1.0})");
    expect_warning(document, "/cameras/0/rules/0/persistence", "persistence_under_sampled");
  }
  {
    // Omitting persistence uses the type default {3, 2.0, 1.5} at 3 FPS -> 6 hits available.
    json document = valid_config();
    document["cameras"][0]["rules"][0].erase("persistence");
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_TRUE(report.ok()) << dump_report(report);
    EXPECT_TRUE(report.warnings.empty()) << dump_report(report);
  }
  {
    json document = valid_config();
    document["cameras"][0]["rules"][0]["persistence"] = parse_literal(
        R"({"min_hits": 7, "window_seconds": 2.0, "release_seconds": 1.5})");
    expect_warning(document, "/cameras/0/rules/0/persistence", "persistence_under_sampled");
  }
}

TEST(ConfigTest, SemanticEvidenceFpsRecommendationAndDiskRatios) {
  {
    json document = valid_config();
    document["runtime"]["analysis_fps"] = 6;
    document["runtime"]["evidence_fps"] = 3;
    expect_warning(document, "/runtime/evidence_fps", "evidence_fps_below_analysis_fps");
  }
  {
    json document = valid_config();
    document["cameras"][0]["runtime_overrides"] =
        parse_literal(R"({"analysis_fps": 6, "evidence_fps": 3})");
    expect_warning(document, "/cameras/0/runtime_overrides", "evidence_fps_below_analysis_fps");
  }
  {
    json document = valid_config();
    document["runtime"]["evidence"]["disk_warn_ratio"] = 0.95;
    document["runtime"]["evidence"]["disk_critical_ratio"] = 0.90;
    expect_error(document, "/runtime/evidence/disk_warn_ratio", "invalid_value");
  }
}

TEST(ConfigTest, ReportJsonShapeAndValidatePipeline) {
  {
    json document = valid_config();
    document["cameras"].push_back(document["cameras"][0]);  // duplicate_id error
    document["cameras"][0]["rules"][0]["target_classes"] = json::array({"forklift"});  // warning
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_FALSE(report.ok());
    EXPECT_TRUE(has_error(report, "/cameras/0/rules/0/target_classes/0", "unknown_class") == false);

    const nlohmann::ordered_json encoded = sentinel::core::config::report_to_json(report);
    EXPECT_EQ(encoded.at("ok"), false);
    ASSERT_TRUE(encoded.at("errors").is_array());
    ASSERT_TRUE(encoded.at("warnings").is_array());
    ASSERT_FALSE(encoded.at("errors").empty());
    for (const auto& entry : encoded.at("errors")) {
      EXPECT_TRUE(entry.contains("path"));
      EXPECT_TRUE(entry.contains("code"));
      EXPECT_TRUE(entry.contains("message"));
      EXPECT_EQ(entry.at("path"), "/cameras/1/id");
      EXPECT_EQ(entry.at("code"), "duplicate_id");
    }
    bool warning_found = false;
    for (const auto& entry : encoded.at("warnings")) {
      if (entry.at("code") == "unknown_class") {
        warning_found = true;
        EXPECT_EQ(entry.at("path"), "/cameras/0/rules/0/target_classes/0");
      }
    }
    EXPECT_TRUE(warning_found) << encoded.dump(2);
  }
  {
    const ValidationReport clean = sentinel::core::config::validate(valid_config());
    const nlohmann::ordered_json encoded = sentinel::core::config::report_to_json(clean);
    EXPECT_EQ(encoded.at("ok"), true);
    EXPECT_TRUE(encoded.at("errors").empty());
    EXPECT_TRUE(encoded.at("warnings").empty());
  }
  {
    // validate() stops after schema errors and does not run semantic checks.
    json document = valid_config();
    document["cameras"].push_back(document["cameras"][0]);  // would be duplicate_id
    document["schema_version"] = "2.0";                     // schema error
    const ValidationReport report = sentinel::core::config::validate(document);
    EXPECT_FALSE(report.ok());
    bool sees_duplicate = false;
    for (const ValidationIssue& issue : report.errors) {
      if (issue.code == "duplicate_id") {
        sees_duplicate = true;
      }
    }
    EXPECT_FALSE(sees_duplicate);
    // validate_semantics is independent and reports the duplicate on its own.
    const ValidationReport semantic = sentinel::core::config::validate_semantics(document);
    EXPECT_TRUE(has_error(semantic, "/cameras/1/id", "duplicate_id"))
        << dump_report(semantic);
  }
}

TEST(ConfigTest, RejectsUnknownIanaTimezones) {
  {
    json document = valid_config();
    document["site"]["timezone"] = "Mars/Phobos";
    expect_error(document, "/site/timezone", "invalid_timezone");
  }
  {
    json document = valid_config();
    document["schedules"][0]["timezone"] = "Not/AZone";
    expect_error(document, "/schedules/0/timezone", "invalid_timezone");
  }
  {
    json document = valid_config();
    document["site"]["timezone"] = "Europe/Berlin";
    document["schedules"][0]["timezone"] = "America/New_York";
    expect_valid(document);
  }
}
