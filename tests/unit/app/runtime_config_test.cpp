#include "app/runtime_config.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"

namespace {

using nlohmann::json;
using sentinel::app::CameraRuntimeConfig;
using sentinel::app::parse_runtime_config;
using sentinel::app::RuntimeConfig;
using sentinel::core::ErrorCode;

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

json second_camera(const json& document) {
  json camera = document.at("cameras").at(0);
  camera["id"] = "off_cam";
  camera["name"] = "Disabled camera";
  camera["enabled"] = false;
  return camera;
}

}  // namespace

TEST(RuntimeConfigTest, ParsesExampleConfig) {
  const auto parsed = parse_runtime_config(load_example());
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const RuntimeConfig& config = parsed.value();
  EXPECT_DOUBLE_EQ(config.analysis_fps, 3.0);
  EXPECT_DOUBLE_EQ(config.evidence_fps, 5.0);
  ASSERT_EQ(config.cameras.size(), 1U);
  const CameraRuntimeConfig& camera = config.cameras.at(0);
  EXPECT_EQ(camera.id, "yard_cam_04");
  EXPECT_EQ(camera.name, "Gate 2 - Loading Bay 2");
  EXPECT_TRUE(camera.url.empty());
  EXPECT_EQ(camera.url_env, "SAFE_SENTINEL_CAM_YARD_04_URL");
  EXPECT_EQ(camera.transport, "tcp");
  EXPECT_EQ(camera.width, 1280);
  EXPECT_EQ(camera.height, 720);
  EXPECT_EQ(camera.stall_timeout_ms, 8000);
  EXPECT_EQ(camera.reconnect_backoff_ms,
            (std::vector<int>{1000, 2000, 5000, 10000, 30000}));
}

TEST(RuntimeConfigTest, AppliesDefaultsForMissingOptionalStreamFields) {
  json document = load_example();
  json& stream = document["cameras"][0]["stream"];
  stream.erase("transport");
  stream.erase("analysis_width");
  stream.erase("analysis_height");
  stream.erase("stall_timeout_seconds");
  stream.erase("reconnect_backoff_seconds");

  const auto parsed = parse_runtime_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const CameraRuntimeConfig& camera = parsed.value().cameras.at(0);
  EXPECT_EQ(camera.transport, "tcp");
  EXPECT_EQ(camera.width, 1280);
  EXPECT_EQ(camera.height, 720);
  EXPECT_EQ(camera.stall_timeout_ms, 8000);
  EXPECT_EQ(camera.reconnect_backoff_ms,
            (std::vector<int>{1000, 2000, 5000, 10000, 30000}));
}

TEST(RuntimeConfigTest, SupportsLiteralUrlAndConvertsFractionalSeconds) {
  json document = load_example();
  json& stream = document["cameras"][0]["stream"];
  stream.erase("url_env");
  stream["url"] = "rtsp://viewer:viewpass@127.0.0.1:8554/live";
  stream["transport"] = "udp";
  stream["stall_timeout_seconds"] = 1.5;
  stream["reconnect_backoff_seconds"] = json::array({0.1, 0.25, 1.5});

  const auto parsed = parse_runtime_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const CameraRuntimeConfig& camera = parsed.value().cameras.at(0);
  EXPECT_EQ(camera.url, "rtsp://viewer:viewpass@127.0.0.1:8554/live");
  EXPECT_TRUE(camera.url_env.empty());
  EXPECT_EQ(camera.transport, "udp");
  EXPECT_EQ(camera.stall_timeout_ms, 1500);
  EXPECT_EQ(camera.reconnect_backoff_ms, (std::vector<int>{100, 250, 1500}));
}

TEST(RuntimeConfigTest, SkipsDisabledCamerasAndKeepsOrder) {
  json document = load_example();
  document["cameras"].push_back(second_camera(document));
  json extra = document["cameras"][0];
  extra["id"] = "aaa_cam";
  extra["name"] = "Second enabled camera";
  document["cameras"].push_back(extra);

  const auto parsed = parse_runtime_config(document);
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const auto& cameras = parsed.value().cameras;
  ASSERT_EQ(cameras.size(), 2U);
  EXPECT_EQ(cameras[0].id, "yard_cam_04");
  EXPECT_EQ(cameras[1].id, "aaa_cam");
}

TEST(RuntimeConfigTest, RejectsMalformedDocuments) {
  {
    const auto parsed = parse_runtime_config(json::array());
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
  {
    json document = load_example();
    document.erase("runtime");
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
  {
    json document = load_example();
    document.erase("cameras");
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
  {
    json document = load_example();
    document["cameras"][0].erase("stream");
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
}

TEST(RuntimeConfigTest, RejectsOutOfRangeValuesDefensively) {
  {
    json document = load_example();
    document["cameras"][0]["stream"]["analysis_width"] = 8;
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
  {
    json document = load_example();
    document["cameras"][0]["stream"]["reconnect_backoff_seconds"] = json::array();
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
  {
    json document = load_example();
    document["cameras"][0]["stream"].erase("url_env");
    const auto parsed = parse_runtime_config(document);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  }
}
