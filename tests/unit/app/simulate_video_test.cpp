#include "app/cli.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <nlohmann/json.hpp>

#include "vision/detector_model.hpp"

namespace {

using nlohmann::json;

std::string fixture_video() {
  return (std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "video" /
          "sample_160x90_10fps.mp4")
      .string();
}

std::string sha256_of(const std::filesystem::path& path) {
  std::string error;
  const std::string hash = sentinel::vision::DetectorModel::sha256_file_hex(path, error);
  EXPECT_TRUE(error.empty()) << error;
  return hash;
}

json square(float x1, float y1, float x2, float y2) {
  return json::array({json::array({x1, y1}), json::array({x2, y1}), json::array({x2, y2}),
                      json::array({x1, y2})});
}

json load_example_raw() {
  const auto path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "configs" / "sentinel.example.json";
  std::ifstream stream(path);
  EXPECT_TRUE(stream.good());
  json document;
  stream >> document;
  return document;
}

// Example site config patched to run the synthetic tiny contract model against
// the committed fixture video, with one zone covering the tiny model's boxes.
json tiny_vision_config(bool motion_gate_enabled) {
  json document = load_example_raw();
  const auto tiny_path = std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" /
                         "models" / "tiny_dfine_contract.onnx";
  document["models"] = json::object();
  document["models"]["tiny_contract"] = json{
      {"path", tiny_path.string()},
      {"sha256", sha256_of(tiny_path)},
      {"family", "dfine"},
      {"input_name", "images"},
      {"input_size", json::array({64, 64})},
      {"color_order", "rgb"},
      {"normalization", "scale_0_1"},
      {"layout", "nchw"},
      {"dtype", "float32"},
      {"license", "test-only"},
      {"class_map", json{{"0", "person"}, {"2", "car"}}}};
  document["runtime"]["inference"] = json{
      {"model_id", "tiny_contract"},
      {"workers", 1},
      {"intra_op_threads", 1},
      {"inter_op_threads", 1},
      {"confidence_threshold", json{{"default", 0.35}}},
      {"min_box_width_norm", json{{"default", 0.0}}}};
  document["runtime"]["motion_gate"] = json{{"enabled", motion_gate_enabled}};
  document["runtime"]["tracker"] = json{{"min_hits_to_confirm", 3},
                                        {"high_score_threshold", 0.5},
                                        {"low_score_threshold", 0.1},
                                        {"confirm_window_seconds", 3.0},
                                        {"max_lost_seconds", 2.0}};
  json camera = document.at("cameras").at(0);
  camera["id"] = "sim_cam";
  camera["name"] = "Simulation camera";
  camera["enabled"] = true;
  camera.erase("runtime_overrides");
  camera["stream"].erase("url_env");
  camera["stream"]["url"] = fixture_video();
  camera["stream"]["analysis_width"] = 160;
  camera["stream"]["analysis_height"] = 120;
  camera["stream"]["stall_timeout_seconds"] = 2;
  camera["stream"]["reconnect_backoff_seconds"] = json::array({0.1});
  camera["zones"] = json::array({json{{"id", "right_bay"},
                                      {"name", "Right bay"},
                                      {"polygon", square(0.4F, 0.3F, 0.9F, 0.9F)}}});
  camera["rules"] = json::array({json{
      {"id", "r_after_hours"},
      {"name", "After-hours presence"},
      {"type", "zone_presence"},
      {"enabled", true},
      {"severity", "high"},
      {"zones", json::array({"right_bay"})},
      {"target_classes", json::array({"person"})},
      {"schedule", "always"},
      {"params", json{{"min_dwell_seconds", 0.0}}},
      {"persistence", json{{"min_hits", 2}, {"window_seconds", 2.0}, {"release_seconds", 1.5}}},
      {"cooldown", json{{"seconds", 60}, {"scope", "zone"}}},
      {"notify", json::array()}}});
  camera["privacy_masks"] = json::array({json{{"id", "right_mask"},
                                             {"polygon", square(0.4F, 0.3F, 0.9F, 0.9F)},
                                             {"exclude_from_analysis", true},
                                             {"exclude_from_evidence", false}}});
  document["cameras"] = json::array({camera});
  return document;
}

class TempFile {
 public:
  explicit TempFile(const std::string& name, const std::string& content) {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_sim_test_" + std::to_string(stamp) + "_" + name);
    std::ofstream stream(path_, std::ios::binary | std::ios::trunc);
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.close();
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

json parse_summary(const std::string& text) {
  try {
    return json::parse(text);
  } catch (const std::exception& error) {
    ADD_FAILURE() << "summary is not valid JSON: " << error.what() << "\n" << text;
    return json::object();
  }
}

json run_and_parse(const std::filesystem::path& video, int& exit_code, double analysis_fps = 3.0,
                   double evidence_fps = 5.0) {
  std::ostringstream out;
  exit_code = sentinel::app::run_simulate_video(video, out, analysis_fps, evidence_fps);
  return parse_summary(out.str());
}

}  // namespace

TEST(SimulateVideoTest, DecodesFixtureAndSamplesAtDefaultRates) {
  int exit_code = -1;
  const json summary = run_and_parse(fixture_video(), exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitOk) << summary.dump();
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("vision"), false);
  EXPECT_EQ(summary.at("video"), fixture_video());
  EXPECT_DOUBLE_EQ(summary.at("analysis_fps").get<double>(), 3.0);
  EXPECT_DOUBLE_EQ(summary.at("evidence_fps").get<double>(), 5.0);
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 4);
  EXPECT_EQ(summary.at("frames_evidence"), 6);
  EXPECT_EQ(summary.at("decode_errors"), 0);
  EXPECT_EQ(summary.at("reconnects"), 0);
  EXPECT_EQ(summary.at("first_pts_ms"), 0);
  EXPECT_EQ(summary.at("last_pts_ms"), 1100);
  EXPECT_FALSE(summary.contains("error"));
}

TEST(SimulateVideoTest, HonorsCustomSamplingRates) {
  int exit_code = -1;
  const json summary = run_and_parse(fixture_video(), exit_code, 2.0, 10.0);
  EXPECT_EQ(exit_code, sentinel::app::kExitOk) << summary.dump();
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 3);
  EXPECT_EQ(summary.at("frames_evidence"), 12);
}

TEST(SimulateVideoTest, ReportsMissingFile) {
  const auto missing = std::filesystem::temp_directory_path() /
                       "sentinel_sim_test_missing_video_xyz.mp4";
  std::error_code ignored;
  std::filesystem::remove(missing, ignored);

  int exit_code = -1;
  const json summary = run_and_parse(missing, exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitStartupFailed);
  EXPECT_EQ(summary.at("ok"), false);
  EXPECT_EQ(summary.at("frames_decoded"), 0);
  ASSERT_TRUE(summary.contains("error"));
  EXPECT_FALSE(summary.at("error").get<std::string>().empty());
}

TEST(SimulateVideoTest, ReportsCorruptInput) {
  const TempFile corrupt("corrupt.mp4", std::string(4096, '\x5a'));
  int exit_code = -1;
  const json summary = run_and_parse(corrupt.path(), exit_code);
  EXPECT_EQ(exit_code, sentinel::app::kExitStartupFailed);
  EXPECT_EQ(summary.at("ok"), false);
  EXPECT_EQ(summary.at("frames_decoded"), 0);
  ASSERT_TRUE(summary.contains("error"));
  EXPECT_FALSE(summary.at("error").get<std::string>().empty());
}

TEST(SimulateVideoTest, TinyModelVisionPipelineYieldsTracksAndZoneDwell) {
  const TempFile config_file("vision_tiny.json", tiny_vision_config(false).dump(2));
  std::ostringstream out;
  const int exit_code = sentinel::app::run_simulate_video(fixture_video(), out, 3.0, 5.0,
                                                          config_file.path(), {});
  const json summary = parse_summary(out.str());
  ASSERT_EQ(exit_code, sentinel::app::kExitOk) << out.str();
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("vision"), true);
  EXPECT_EQ(summary.at("camera_id"), "sim_cam");
  EXPECT_EQ(summary.at("model_id"), "tiny_contract");
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 4);
  EXPECT_EQ(summary.at("frames_evidence"), 6);
  EXPECT_EQ(summary.at("detector_runs"), 4);
  EXPECT_EQ(summary.at("gate_skips"), 0);
  EXPECT_EQ(summary.at("detections_total"), 8);
  EXPECT_EQ(summary.at("backend_decode_errors"), 0);

  const json& tracks = summary.at("tracks");
  ASSERT_EQ(tracks.size(), 2U);
  bool saw_person = false;
  bool saw_car = false;
  for (const auto& track : tracks) {
    ASSERT_EQ(track.at("state"), "confirmed");
    EXPECT_EQ(track.at("hits"), 4);
    const std::string name = track.at("class_name").get<std::string>();
    const auto& dwell = track.at("zone_dwell").at("right_bay");
    EXPECT_EQ(dwell.at("inside"), true);
    EXPECT_NEAR(dwell.at("max_dwell_seconds").get<double>(), 1.0, 1e-6);
    if (name == "person") {
      saw_person = true;
      EXPECT_EQ(track.at("class_id"), 0);
    } else if (name == "car") {
      saw_car = true;
      EXPECT_EQ(track.at("class_id"), 2);
    }
  }
  EXPECT_TRUE(saw_person);
  EXPECT_TRUE(saw_car);
  const auto& zone = summary.at("zones").at("right_bay");
  EXPECT_NEAR(zone.at("max_dwell_seconds").get<double>(), 1.0, 1e-6);
  EXPECT_EQ(zone.at("track_ids").size(), 2U);

  // Deterministic rule event lifecycle (confirmed at t=1000 ms, closed at end).
  ASSERT_TRUE(summary.contains("events"));
  const json& events = summary.at("events");
  ASSERT_EQ(events.size(), 2U) << events.dump();
  const json& confirmed = events.at(0);
  const json& closed = events.at(1);
  EXPECT_EQ(confirmed.at("kind"), "confirmed");
  EXPECT_EQ(confirmed.at("rule_id"), "r_after_hours");
  EXPECT_EQ(confirmed.at("rule_name"), "After-hours presence");
  EXPECT_EQ(confirmed.at("rule_type"), "zone_presence");
  EXPECT_EQ(confirmed.at("zone_id"), "right_bay");
  EXPECT_EQ(confirmed.at("severity"), "high");
  EXPECT_EQ(confirmed.at("started_mono_ms"), 1000);
  EXPECT_EQ(confirmed.at("hits"), 2);
  EXPECT_EQ(confirmed.at("track_ids"), (json::array({1})));
  EXPECT_NEAR(confirmed.at("metrics").at("dwell_seconds").get<double>(), 1.0, 1e-6);
  EXPECT_EQ(confirmed.at("event_id").get<std::string>().rfind("evt_", 0), 0U);
  EXPECT_EQ(closed.at("kind"), "closed");
  EXPECT_EQ(closed.at("event_id"), confirmed.at("event_id"));
  EXPECT_EQ(closed.at("updated_utc_ms"), confirmed.at("updated_utc_ms"));

  // The same input produces identical events (deterministic ids & metrics).
  std::ostringstream second_out;
  const int second_exit = sentinel::app::run_simulate_video(
      fixture_video(), second_out, 3.0, 5.0, config_file.path(), {});
  ASSERT_EQ(second_exit, sentinel::app::kExitOk);
  const json second_summary = parse_summary(second_out.str());
  EXPECT_EQ(second_summary.at("events"), events);
}

TEST(SimulateVideoTest, MotionGatePartitionsAnalysisFrames) {
  const TempFile config_file("vision_gate.json", tiny_vision_config(true).dump(2));
  std::ostringstream out;
  const int exit_code = sentinel::app::run_simulate_video(fixture_video(), out, 3.0, 5.0,
                                                          config_file.path(), {});
  ASSERT_EQ(exit_code, sentinel::app::kExitOk) << out.str();
  const json summary = parse_summary(out.str());
  EXPECT_EQ(summary.at("vision"), true);
  EXPECT_EQ(summary.at("frames_analyzed"), 4);
  const int detector_runs = summary.at("detector_runs").get<int>();
  const int gate_skips = summary.at("gate_skips").get<int>();
  EXPECT_EQ(detector_runs + gate_skips, 4);
  EXPECT_GE(detector_runs, 1);  // warm-start frame always runs the detector
  EXPECT_TRUE(summary.contains("tracks"));
  EXPECT_TRUE(summary.contains("zones"));
}

TEST(SimulateVideoTest, RejectsInvalidConfigInVisionMode) {
  json document = tiny_vision_config(false);
  document["schema_version"] = "2.0";
  const TempFile config_file("vision_invalid.json", document.dump(2));
  std::ostringstream out;
  const int exit_code = sentinel::app::run_simulate_video(fixture_video(), out, 3.0, 5.0,
                                                          config_file.path(), {});
  EXPECT_EQ(exit_code, sentinel::app::kExitConfigInvalid);
  const json summary = parse_summary(out.str());
  EXPECT_EQ(summary.at("ok"), false);
  ASSERT_TRUE(summary.contains("error"));
  EXPECT_FALSE(summary.at("error").get<std::string>().empty());
}

TEST(SimulateVideoTest, RealDfineModelWhenPresent) {
  const auto model_path =
      std::filesystem::path(SENTINEL_SOURCE_DIR) / "models" / "dfine_nano.onnx";
  if (!std::filesystem::exists(model_path)) {
    GTEST_SKIP() << "models/dfine_nano.onnx not present (export with tools/export_models.py)";
  }
  json document = load_example_raw();
  document["models"]["dfine_nano_coco_v1"]["path"] = model_path.string();
  document["models"]["dfine_nano_coco_v1"]["sha256"] = sha256_of(model_path);
  json camera = document.at("cameras").at(0);
  camera.erase("runtime_overrides");
  camera["stream"].erase("url_env");
  camera["stream"]["url"] = fixture_video();
  camera["stream"]["analysis_width"] = 160;
  camera["stream"]["analysis_height"] = 120;
  camera["stream"]["stall_timeout_seconds"] = 2;
  camera["stream"]["reconnect_backoff_seconds"] = json::array({0.1});
  document["cameras"] = json::array({camera});

  const TempFile config_file("vision_real.json", document.dump(2));
  std::ostringstream out;
  const int exit_code = sentinel::app::run_simulate_video(fixture_video(), out, 3.0, 5.0,
                                                          config_file.path(), {});
  ASSERT_EQ(exit_code, sentinel::app::kExitOk) << out.str();
  const json summary = parse_summary(out.str());
  EXPECT_EQ(summary.at("ok"), true);
  EXPECT_EQ(summary.at("vision"), true);
  EXPECT_EQ(summary.at("model_id"), "dfine_nano_coco_v1");
  EXPECT_EQ(summary.at("frames_decoded"), 12);
  EXPECT_EQ(summary.at("frames_analyzed"), 4);
  EXPECT_EQ(summary.at("detector_runs").get<int>() + summary.at("gate_skips").get<int>(), 4);
  EXPECT_GE(summary.at("detector_runs").get<int>(), 1);
  EXPECT_EQ(summary.at("backend_decode_errors"), 0);
  EXPECT_TRUE(summary.at("tracks").is_array());
  EXPECT_TRUE(summary.at("zones").is_object());
}
