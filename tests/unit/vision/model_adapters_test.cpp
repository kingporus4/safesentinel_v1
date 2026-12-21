#include "vision/model_adapters.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "vision/detection.hpp"
#include "vision/model_adapter.hpp"

using nlohmann::json;
using sentinel::vision::AdapterSettings;
using sentinel::vision::class_agnostic_nms;
using sentinel::vision::Detection;
using sentinel::vision::DfineAdapter;
using sentinel::vision::GenericNmsAdapter;
using sentinel::vision::NmsOptions;
using sentinel::vision::PreprocessMeta;
using sentinel::vision::YoloV8Adapter;

namespace {

Ort::Env& ort_env() {
  static Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "vision_adapter_test");
  return env;
}

Ort::MemoryInfo cpu_memory() {
  return Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
}

Ort::Value make_i64(const std::vector<std::int64_t>& data, const std::vector<std::int64_t>& shape) {
  (void)ort_env();
  return Ort::Value::CreateTensor<std::int64_t>(cpu_memory(), const_cast<std::int64_t*>(data.data()),
                                                data.size(), shape.data(), shape.size());
}

Ort::Value make_f32(const std::vector<float>& data, const std::vector<std::int64_t>& shape) {
  (void)ort_env();
  return Ort::Value::CreateTensor<float>(cpu_memory(), const_cast<float*>(data.data()), data.size(),
                                         shape.data(), shape.size());
}

PreprocessMeta identity_meta(int width, int height) {
  PreprocessMeta meta;
  meta.source_width = width;
  meta.source_height = height;
  meta.input_width = width;
  meta.input_height = height;
  meta.scale = 1.0F;
  return meta;
}

AdapterSettings basic_settings() {
  AdapterSettings settings;
  settings.class_map = {{0, "person"}, {1, "bicycle"}, {2, "car"}};
  settings.confidence_default = 0.35F;
  return settings;
}

template <typename T>
std::vector<T> read_binary(const std::filesystem::path& path) {
  std::ifstream stream(path, std::ios::binary);
  std::vector<T> data;
  if (!stream) {
    ADD_FAILURE() << "cannot open " << path.string();
    return data;
  }
  stream.seekg(0, std::ios::end);
  const std::streamoff size = stream.tellg();
  stream.seekg(0, std::ios::beg);
  if (size <= 0 || size % static_cast<std::streamoff>(sizeof(T)) != 0) {
    ADD_FAILURE() << "unexpected fixture size for " << path.string();
    return data;
  }
  data.resize(static_cast<std::size_t>(size) / sizeof(T));
  stream.read(reinterpret_cast<char*>(data.data()), size);
  return data;
}

std::filesystem::path golden_dir() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "golden" /
         "dfine_nano_coco_v1";
}

}  // namespace

TEST(DfineAdapterTest, DecodesRecordedGoldenTensors) {
  const auto dir = golden_dir();
  const auto labels = read_binary<std::int64_t>(dir / "labels.i64");
  const auto boxes = read_binary<float>(dir / "boxes.f32");
  const auto scores = read_binary<float>(dir / "scores.f32");
  ASSERT_EQ(labels.size(), 300U);
  ASSERT_EQ(boxes.size(), 300U * 4U);
  ASSERT_EQ(scores.size(), 300U);

  std::ifstream expected_stream(dir / "expected.json");
  ASSERT_TRUE(expected_stream.good());
  json fixture;
  expected_stream >> fixture;

  AdapterSettings settings;
  for (const auto& [key, value] : fixture.at("settings").at("class_map").items()) {
    settings.class_map.emplace(std::stoi(key), value.get<std::string>());
  }
  settings.confidence_default = fixture.at("settings").at("confidence_default").get<float>();
  for (const auto& [key, value] : fixture.at("settings").at("confidence_by_class").items()) {
    settings.confidence_by_class.emplace(key, value.get<float>());
  }
  settings.min_box_width_default =
      fixture.at("settings").at("min_box_width_default").get<float>();
  for (const auto& [key, value] : fixture.at("settings").at("min_box_width_by_class").items()) {
    settings.min_box_width_by_class.emplace(key, value.get<float>());
  }

  PreprocessMeta meta;
  const json& preprocess = fixture.at("preprocess");
  meta.source_width = preprocess.at("source_width").get<int>();
  meta.source_height = preprocess.at("source_height").get<int>();
  meta.input_width = preprocess.at("input_width").get<int>();
  meta.input_height = preprocess.at("input_height").get<int>();
  meta.scale = preprocess.at("scale").get<float>();
  meta.pad_x = preprocess.at("pad_x").get<float>();
  meta.pad_y = preprocess.at("pad_y").get<float>();

  const std::int64_t count = static_cast<std::int64_t>(labels.size());
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_i64(labels, {1, count}));
  outputs.push_back(make_f32(boxes, {1, count, 4}));
  outputs.push_back(make_f32(scores, {1, count}));

  DfineAdapter adapter(settings);
  const std::vector<Detection> decoded = adapter.decode(outputs, meta);
  const json& expected = fixture.at("expected");
  ASSERT_EQ(decoded.size(), expected.size());
  for (std::size_t i = 0; i < decoded.size(); ++i) {
    const json& exp = expected.at(i);
    EXPECT_EQ(decoded[i].class_id, exp.at("class_id").get<int>()) << "index " << i;
    EXPECT_EQ(decoded[i].class_name, exp.at("class_name").get<std::string>()) << "index " << i;
    EXPECT_NEAR(decoded[i].score, exp.at("score").get<float>(), 1e-6F) << "index " << i;
    EXPECT_NEAR(decoded[i].x1, exp.at("x1").get<double>(), 2e-5) << "index " << i;
    EXPECT_NEAR(decoded[i].y1, exp.at("y1").get<double>(), 2e-5) << "index " << i;
    EXPECT_NEAR(decoded[i].x2, exp.at("x2").get<double>(), 2e-5) << "index " << i;
    EXPECT_NEAR(decoded[i].y2, exp.at("y2").get<double>(), 2e-5) << "index " << i;
    EXPECT_NEAR(decoded[i].anchor_x, exp.at("anchor_x").get<double>(), 2e-5) << "index " << i;
    EXPECT_NEAR(decoded[i].anchor_y, exp.at("anchor_y").get<double>(), 2e-5) << "index " << i;
  }
}

TEST(DfineAdapterTest, FiltersThresholdsClassesTinyBoxesAndNonFiniteValues) {
  AdapterSettings settings = basic_settings();
  settings.confidence_by_class["car"] = 0.5F;
  settings.min_box_width_by_class["person"] = 0.02F;
  DfineAdapter adapter(settings);
  const PreprocessMeta meta = identity_meta(100, 100);
  const float nan = std::numeric_limits<float>::quiet_NaN();

  std::vector<std::int64_t> labels{0, 2, 0, 9, 0, 0, 0};
  std::vector<float> boxes{
      10, 10, 30, 40,     // person, kept (width 0.2)
      10, 10, 30, 40,     // car below 0.5 -> dropped
      10, 10, 11, 20,     // person width 0.01 < 0.02 -> dropped
      10, 10, 50, 50,     // unknown class id 9 -> dropped
      10, 10, 30, 40,     // NaN score -> dropped
      nan, 10, 30, 40,    // NaN box -> dropped
      50, 50, 80, 90,     // person, kept
  };
  std::vector<float> scores{0.9F, 0.45F, 0.5F, 0.99F, nan, 0.8F, 0.6F};
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_i64(labels, {1, static_cast<std::int64_t>(labels.size())}));
  outputs.push_back(make_f32(boxes, {1, static_cast<std::int64_t>(labels.size()), 4}));
  outputs.push_back(make_f32(scores, {1, static_cast<std::int64_t>(scores.size())}));

  const std::vector<Detection> detections = adapter.decode(outputs, meta);
  ASSERT_EQ(detections.size(), 2U);
  EXPECT_EQ(detections[0].class_name, "person");
  EXPECT_FLOAT_EQ(detections[0].score, 0.9F);
  EXPECT_FLOAT_EQ(detections[0].x1, 0.1F);
  EXPECT_FLOAT_EQ(detections[0].y1, 0.1F);
  EXPECT_FLOAT_EQ(detections[0].x2, 0.3F);
  EXPECT_FLOAT_EQ(detections[0].y2, 0.4F);
  EXPECT_FLOAT_EQ(detections[0].anchor_x, 0.2F);
  EXPECT_FLOAT_EQ(detections[0].anchor_y, 0.4F);

  EXPECT_FLOAT_EQ(detections[1].score, 0.6F);
  EXPECT_FLOAT_EQ(detections[1].x1, 0.5F);
  EXPECT_FLOAT_EQ(detections[1].y2, 0.9F);
  EXPECT_FLOAT_EQ(detections[1].anchor_x, 0.65F);
  EXPECT_FLOAT_EQ(detections[1].anchor_y, 0.9F);
}

TEST(DfineAdapterTest, UndoesLetterboxAndClampsBoxes) {
  DfineAdapter adapter(basic_settings());
  PreprocessMeta meta;
  meta.source_width = 160;
  meta.source_height = 90;
  meta.input_width = 640;
  meta.input_height = 640;
  meta.scale = 4.0F;
  meta.pad_x = 0.0F;
  meta.pad_y = 140.0F;

  std::vector<std::int64_t> labels{0, 0};
  std::vector<float> boxes{0, 140, 640, 500, -40, 100, 100, 200};
  std::vector<float> scores{0.9F, 0.8F};
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_i64(labels, {1, 2}));
  outputs.push_back(make_f32(boxes, {1, 2, 4}));
  outputs.push_back(make_f32(scores, {1, 2}));

  const std::vector<Detection> detections = adapter.decode(outputs, meta);
  ASSERT_EQ(detections.size(), 2U);
  EXPECT_FLOAT_EQ(detections[0].x1, 0.0F);
  EXPECT_FLOAT_EQ(detections[0].y1, 0.0F);
  EXPECT_FLOAT_EQ(detections[0].x2, 1.0F);
  EXPECT_FLOAT_EQ(detections[0].y2, 1.0F);
  EXPECT_FLOAT_EQ(detections[0].anchor_x, 0.5F);
  EXPECT_FLOAT_EQ(detections[0].anchor_y, 1.0F);

  // Clamped left/top edges; box partly inside the top letterbox band.
  EXPECT_FLOAT_EQ(detections[1].x1, 0.0F);
  EXPECT_FLOAT_EQ(detections[1].y1, 0.0F);
  EXPECT_NEAR(detections[1].x2, 100.0F / 4.0F / 160.0F, 1e-6F);
  EXPECT_NEAR(detections[1].y2, 60.0F / 4.0F / 90.0F, 1e-6F);
}

TEST(DfineAdapterTest, RejectsMalformedOutputs) {
  DfineAdapter adapter(basic_settings());
  const PreprocessMeta meta = identity_meta(100, 100);
  std::vector<std::int64_t> labels{0};
  std::vector<float> boxes{10, 10, 30, 30};
  std::vector<float> scores{0.9F};

  std::vector<Ort::Value> too_few;
  too_few.push_back(make_i64(labels, {1, 1}));
  too_few.push_back(make_f32(boxes, {1, 1, 4}));
  EXPECT_TRUE(adapter.decode(too_few, meta).empty());

  std::vector<Ort::Value> wrong_type;
  wrong_type.push_back(make_f32(scores, {1, 1}));
  wrong_type.push_back(make_f32(boxes, {1, 1, 4}));
  wrong_type.push_back(make_f32(scores, {1, 1}));
  EXPECT_TRUE(adapter.decode(wrong_type, meta).empty());

  std::vector<float> two_scores{0.9F, 0.8F};
  std::vector<Ort::Value> mismatched;
  mismatched.push_back(make_i64(labels, {1, 1}));
  mismatched.push_back(make_f32(boxes, {1, 1, 4}));
  mismatched.push_back(make_f32(two_scores, {1, 2}));
  EXPECT_TRUE(adapter.decode(mismatched, meta).empty());

  PreprocessMeta bad_meta = meta;
  bad_meta.scale = 0.0F;
  std::vector<Ort::Value> valid;
  valid.push_back(make_i64(labels, {1, 1}));
  valid.push_back(make_f32(boxes, {1, 1, 4}));
  valid.push_back(make_f32(scores, {1, 1}));
  EXPECT_TRUE(adapter.decode(valid, bad_meta).empty());
}

TEST(YoloV8AdapterTest, DecodesChannelsFirstAndAppliesNms) {
  YoloV8Adapter adapter(basic_settings());
  const PreprocessMeta meta = identity_meta(100, 100);
  constexpr int kAnchors = 8;
  const std::vector<int64_t> shape{1, 6, kAnchors};  // 4 box + 2 classes
  // channels-first layout [1, 6, 8]; anchors 3..7 are empty.
  std::vector<float> data(static_cast<std::size_t>(6 * kAnchors), 0.0F);
  const auto set = [&data](int channel, int anchor, float value) {
    data[static_cast<std::size_t>(channel) * kAnchors + static_cast<std::size_t>(anchor)] = value;
  };
  set(0, 0, 20); set(1, 0, 20); set(2, 0, 20); set(3, 0, 20);
  set(4, 0, 0.9F); set(5, 0, 0.1F);
  set(0, 1, 20); set(1, 1, 20); set(2, 1, 20); set(3, 1, 20);
  set(4, 1, 0.1F); set(5, 1, 0.8F);
  set(0, 2, 70); set(1, 2, 70); set(2, 2, 20); set(3, 2, 20);
  set(4, 2, 0.2F); set(5, 2, 0.7F);
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_f32(data, shape));
  const std::vector<Detection> detections = adapter.decode(outputs, meta);
  ASSERT_EQ(detections.size(), 2U);
  // Anchor 0 (person 0.9) suppresses anchor 1 (car 0.8) by class-agnostic NMS.
  EXPECT_EQ(detections[0].class_id, 0);
  EXPECT_EQ(detections[0].class_name, "person");
  EXPECT_FLOAT_EQ(detections[0].score, 0.9F);
  EXPECT_FLOAT_EQ(detections[0].x1, 0.1F);
  EXPECT_FLOAT_EQ(detections[0].y1, 0.1F);
  EXPECT_FLOAT_EQ(detections[0].x2, 0.3F);
  EXPECT_FLOAT_EQ(detections[0].y2, 0.3F);
  EXPECT_EQ(detections[1].class_id, 1);
  EXPECT_FLOAT_EQ(detections[1].score, 0.7F);
  EXPECT_FLOAT_EQ(detections[1].x1, 0.6F);
  EXPECT_FLOAT_EQ(detections[1].y2, 0.8F);

  // Same data in anchors-first layout [1, 8, 6].
  std::vector<float> transposed(static_cast<std::size_t>(6 * kAnchors), 0.0F);
  for (int anchor = 0; anchor < kAnchors; ++anchor) {
    for (int channel = 0; channel < 6; ++channel) {
      transposed[static_cast<std::size_t>(anchor * 6 + channel)] =
          data[static_cast<std::size_t>(channel * kAnchors + anchor)];
    }
  }
  std::vector<Ort::Value> transposed_outputs;
  transposed_outputs.push_back(make_f32(transposed, {1, kAnchors, 6}));
  const std::vector<Detection> decoded_transposed = adapter.decode(transposed_outputs, meta);
  ASSERT_EQ(decoded_transposed.size(), 2U);
  EXPECT_EQ(decoded_transposed[0].class_name, "person");
  EXPECT_FLOAT_EQ(decoded_transposed[1].score, 0.7F);
}

TEST(YoloV8AdapterTest, DropThresholdSmallBoxesAndUnknownClasses) {
  AdapterSettings settings = basic_settings();
  settings.min_box_width_by_class["person"] = 0.05F;
  YoloV8Adapter adapter(settings);
  const PreprocessMeta meta = identity_meta(100, 100);
  constexpr int kAnchors = 16;
  // 4 box + 4 classes (class 3 unknown), channels-first [1, 8, 16].
  std::vector<float> data(static_cast<std::size_t>(8 * kAnchors), 0.0F);
  const auto set = [&data](int channel, int anchor, float value) {
    data[static_cast<std::size_t>(channel) * kAnchors + static_cast<std::size_t>(anchor)] = value;
  };
  // anchor 0: person tiny (w=2px -> 0.02 < 0.05) score 0.95 -> dropped
  set(0, 0, 10); set(1, 0, 10); set(2, 0, 2); set(3, 0, 10); set(4, 0, 0.95F);
  // anchor 1: class 3 (unknown) score 0.99 -> dropped
  set(0, 1, 50); set(1, 1, 50); set(2, 1, 20); set(3, 1, 20); set(7, 1, 0.99F);
  // anchor 2: person below threshold 0.2 -> dropped
  set(0, 2, 30); set(1, 2, 30); set(2, 2, 20); set(3, 2, 20); set(4, 2, 0.2F);
  // anchor 3: person kept
  set(0, 3, 40); set(1, 3, 40); set(2, 3, 20); set(3, 3, 20); set(4, 3, 0.6F);
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_f32(data, {1, 8, kAnchors}));
  const std::vector<Detection> detections = adapter.decode(outputs, meta);
  ASSERT_EQ(detections.size(), 1U);
  EXPECT_FLOAT_EQ(detections[0].score, 0.6F);
  EXPECT_FLOAT_EQ(detections[0].x1, 0.3F);
  EXPECT_FLOAT_EQ(detections[0].y1, 0.3F);
  EXPECT_FLOAT_EQ(detections[0].x2, 0.5F);
  EXPECT_FLOAT_EQ(detections[0].y2, 0.5F);
}

TEST(GenericNmsAdapterTest, DecodesRowsAndAppliesNms) {
  GenericNmsAdapter adapter(basic_settings(), NmsOptions{0.5F, 10});
  const PreprocessMeta meta = identity_meta(100, 100);
  std::vector<float> rows{
      10, 10, 30, 30, 0.9F, 0.0F,   // person, kept
      12, 12, 32, 32, 0.8F, 2.0F,   // car overlapping person -> suppressed (class-agnostic)
      60, 60, 90, 90, 0.7F, 2.0F,   // car, kept
      0, 0, 20, 20, 0.99F, 7.0F,    // unknown class 7 -> dropped
      0, 0, 20, 20, 0.1F, 0.0F,     // below threshold -> dropped
  };
  std::vector<Ort::Value> outputs;
  outputs.push_back(make_f32(rows, {5, 6}));
  const std::vector<Detection> detections = adapter.decode(outputs, meta);
  ASSERT_EQ(detections.size(), 2U);
  EXPECT_EQ(detections[0].class_name, "person");
  EXPECT_FLOAT_EQ(detections[0].score, 0.9F);
  EXPECT_FLOAT_EQ(detections[0].x2, 0.3F);
  EXPECT_EQ(detections[1].class_name, "car");
  EXPECT_FLOAT_EQ(detections[1].x1, 0.6F);
  EXPECT_FLOAT_EQ(detections[1].anchor_y, 0.9F);

  std::vector<Ort::Value> bad;
  bad.push_back(make_f32(rows, {5, 5}));
  EXPECT_TRUE(adapter.decode(bad, meta).empty());
}

TEST(NmsTest, SuppressesOverlapsRespectsLimitAndOrder) {
  Detection a;
  a.x1 = 0.1F; a.y1 = 0.1F; a.x2 = 0.3F; a.y2 = 0.3F; a.score = 0.7F; a.class_id = 1;
  Detection b = a;
  b.x1 = 0.11F; b.x2 = 0.31F; b.score = 0.9F; b.class_id = 0;
  Detection c;
  c.x1 = 0.6F; c.y1 = 0.6F; c.x2 = 0.8F; c.y2 = 0.8F; c.score = 0.8F; c.class_id = 2;
  Detection touching;
  touching.x1 = 0.3F; touching.y1 = 0.1F; touching.x2 = 0.5F; touching.y2 = 0.3F;
  touching.score = 0.5F;

  const auto kept = class_agnostic_nms({a, c, b, touching}, 0.45F, 10);
  ASSERT_EQ(kept.size(), 3U);
  EXPECT_FLOAT_EQ(kept[0].score, 0.9F);
  EXPECT_FLOAT_EQ(kept[1].score, 0.8F);
  EXPECT_FLOAT_EQ(kept[2].score, 0.5F);

  const auto limited = class_agnostic_nms({a, c, b, touching}, 0.45F, 1);
  ASSERT_EQ(limited.size(), 1U);
  EXPECT_FLOAT_EQ(limited[0].score, 0.9F);
}
