#include "vision/onnx_runtime_backend.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include "core/result.hpp"
#include "vision/detection.hpp"
#include "vision/detector_model.hpp"

using sentinel::core::ErrorCode;
using sentinel::vision::ColorOrder;
using sentinel::vision::Detection;
using sentinel::vision::DetectorModel;
using sentinel::vision::DetectorModelOptions;
using sentinel::vision::ModelFamily;
using sentinel::vision::ModelSpec;
using sentinel::vision::Normalization;
using sentinel::vision::OnnxRuntimeBackend;
using sentinel::vision::TensorLayout;

namespace {

std::filesystem::path tiny_model_path() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "tests" / "fixtures" / "models" /
         "tiny_dfine_contract.onnx";
}

std::filesystem::path real_model_path() {
  return std::filesystem::path(SENTINEL_SOURCE_DIR) / "models" / "dfine_nano.onnx";
}

std::string file_sha256(const std::filesystem::path& path) {
  std::string error;
  const std::string hash = DetectorModel::sha256_file_hex(path, error);
  EXPECT_TRUE(error.empty()) << error;
  return hash;
}

ModelSpec tiny_spec() {
  ModelSpec spec;
  spec.model_id = "tiny_dfine_contract";
  spec.family = ModelFamily::dfine;
  spec.model_path = tiny_model_path();
  spec.expected_sha256 = file_sha256(spec.model_path);
  spec.input_name = "images";
  spec.input_size = {64, 64};
  spec.color_order = ColorOrder::rgb;
  spec.normalization = Normalization::scale_0_1;
  spec.layout = TensorLayout::nchw;
  spec.adapter_settings.class_map = {{0, "person"}, {2, "car"}};
  spec.adapter_settings.confidence_default = 0.35F;
  return spec;
}

}  // namespace

TEST(DetectorModelTest, LoadsTinyContractModelAndRunsBackend) {
  auto loaded = DetectorModel::load(tiny_spec());
  ASSERT_TRUE(loaded.ok()) << loaded.error().describe();
  const auto model = loaded.value();
  ASSERT_NE(model, nullptr);
  EXPECT_EQ(model->primary_input_name(), "images");
  EXPECT_EQ(model->target_sizes_input_name(), "orig_target_sizes");
  EXPECT_TRUE(model->expects_target_sizes());
  EXPECT_EQ(model->output_names(), (std::vector<std::string>{"labels", "boxes", "scores"}));
  EXPECT_EQ(model->family_name(), "dfine");
  EXPECT_EQ(model->spec().expected_sha256, tiny_spec().expected_sha256);
  EXPECT_GE(model->load_ms(), 0.0);

  OnnxRuntimeBackend backend(model);
  cv::Mat frame(120, 160, CV_8UC3, cv::Scalar(10, 20, 30));
  const std::vector<Detection> first = backend.detect(frame);
  ASSERT_EQ(first.size(), 2U) << "decode_errors=" << backend.decode_errors();
  EXPECT_EQ(first[0].class_id, 0);
  EXPECT_EQ(first[0].class_name, "person");
  EXPECT_NEAR(first[0].score, 0.92F, 1e-6F);
  EXPECT_NEAR(first[0].x1, 0.25F, 1e-5F);
  EXPECT_NEAR(first[0].y1, 1.0F / 3.0F, 1e-4F);
  EXPECT_NEAR(first[0].x2, 0.75F, 1e-5F);
  EXPECT_NEAR(first[0].y2, 0.8333333F, 1e-4F);
  EXPECT_NEAR(first[0].anchor_x, 0.5F, 1e-5F);
  EXPECT_NEAR(first[0].anchor_y, 0.8333333F, 1e-4F);
  EXPECT_EQ(first[1].class_id, 2);
  EXPECT_EQ(first[1].class_name, "car");
  EXPECT_NEAR(first[1].score, 0.55F, 1e-6F);
  EXPECT_NEAR(first[1].x1, 0.375F, 1e-5F);
  EXPECT_NEAR(first[1].x2, 0.875F, 1e-5F);
  EXPECT_EQ(backend.inference_count(), 1U);
  EXPECT_EQ(backend.decode_errors(), 0U);

  cv::Mat second_frame(480, 640, CV_8UC3, cv::Scalar(200, 100, 50));
  const std::vector<Detection> second = backend.detect(second_frame);
  EXPECT_EQ(second.size(), 2U);
  EXPECT_EQ(backend.inference_count(), 2U);
  EXPECT_EQ(backend.decode_errors(), 0U);
}

TEST(DetectorModelTest, LoadsWhenWarmupIsDisabled) {
  DetectorModelOptions options;
  options.warmup_runs = 0;
  options.intra_op_threads = 1;
  auto loaded = DetectorModel::load(tiny_spec(), options);
  ASSERT_TRUE(loaded.ok()) << loaded.error().describe();
  OnnxRuntimeBackend backend(loaded.value());
  const auto detections = backend.detect(cv::Mat(120, 160, CV_8UC3, cv::Scalar(0, 0, 0)));
  EXPECT_EQ(detections.size(), 2U);
}

TEST(DetectorModelTest, VerifiesSha256AndRejectsMismatch) {
  ModelSpec spec = tiny_spec();
  spec.expected_sha256 = std::string(64, '0');
  auto loaded = DetectorModel::load(spec);
  ASSERT_FALSE(loaded.ok());
  EXPECT_EQ(loaded.error().code, ErrorCode::validation_error);
  EXPECT_NE(loaded.error().message.find("sha256"), std::string::npos);
  EXPECT_EQ(loaded.error().context, "tiny_dfine_contract");

  ModelSpec no_hash = tiny_spec();
  no_hash.expected_sha256.clear();
  auto rejected = DetectorModel::load(no_hash);
  ASSERT_FALSE(rejected.ok());
  EXPECT_EQ(rejected.error().code, ErrorCode::validation_error);
}

TEST(DetectorModelTest, RejectsMissingFileAndShapeMismatch) {
  ModelSpec missing = tiny_spec();
  missing.model_path =
      std::filesystem::temp_directory_path() / "sentinel_missing_model_xyz.onnx";
  missing.expected_sha256 = std::string(64, 'a');
  auto loaded_missing = DetectorModel::load(missing);
  ASSERT_FALSE(loaded_missing.ok());
  EXPECT_EQ(loaded_missing.error().code, ErrorCode::io_error);

  ModelSpec mismatch = tiny_spec();
  mismatch.input_size = {128, 128};
  auto loaded_mismatch = DetectorModel::load(mismatch);
  ASSERT_FALSE(loaded_mismatch.ok());
  EXPECT_EQ(loaded_mismatch.error().code, ErrorCode::validation_error);
  EXPECT_NE(loaded_mismatch.error().message.find("input shape"), std::string::npos);
}

TEST(DetectorModelTest, LoadsRealDfineModelWhenPresent) {
  const auto path = real_model_path();
  if (!std::filesystem::exists(path)) {
    GTEST_SKIP() << "models/dfine_nano.onnx not present (export with tools/export_models.py)";
  }
  ModelSpec spec;
  spec.model_id = "dfine_nano_coco_v1";
  spec.family = ModelFamily::dfine;
  spec.model_path = path;
  spec.expected_sha256 = "13ef4751802907ccd531d2f07c4cfd5792b4136ef79e868f676f948d7a08936d";
  spec.input_name = "images";
  spec.input_size = {640, 640};
  spec.adapter_settings.class_map = {{0, "person"}, {1, "bicycle"}, {2, "car"},
                                     {3, "motorcycle"}, {5, "bus"}, {7, "truck"}};
  spec.adapter_settings.confidence_default = 0.35F;
  spec.adapter_settings.confidence_by_class = {
      {"person", 0.35F}, {"truck", 0.40F}, {"car", 0.40F}};
  spec.adapter_settings.min_box_width_by_class = {{"person", 0.012F}};

  auto loaded = DetectorModel::load(spec);
  ASSERT_TRUE(loaded.ok()) << loaded.error().describe();
  const auto model = loaded.value();
  EXPECT_GT(model->load_ms(), 0.0);
  EXPECT_EQ(model->spec().expected_sha256,
            "13ef4751802907ccd531d2f07c4cfd5792b4136ef79e868f676f948d7a08936d");

  OnnxRuntimeBackend backend(model);
  cv::Mat frame(576, 768, CV_8UC3, cv::Scalar(60, 70, 80));
  cv::rectangle(frame, cv::Rect(200, 150, 120, 260), cv::Scalar(20, 120, 200), cv::FILLED);
  const std::vector<Detection> detections = backend.detect(frame);
  EXPECT_EQ(backend.inference_count(), 1U);
  EXPECT_EQ(backend.decode_errors(), 0U);
  for (const Detection& detection : detections) {
    EXPECT_FALSE(detection.class_name.empty());
    EXPECT_GE(detection.score, 0.35F);
    EXPECT_LE(detection.score, 1.0F + 1e-5F);
    EXPECT_GE(detection.x1, 0.0F);
    EXPECT_LE(detection.x1, 1.0F);
    EXPECT_GE(detection.x2, 0.0F);
    EXPECT_LE(detection.x2, 1.0F);
    EXPECT_GE(detection.y1, 0.0F);
    EXPECT_LE(detection.y2, 1.0F);
    EXPECT_LT(detection.x1, detection.x2);
    EXPECT_LT(detection.y1, detection.y2);
    EXPECT_NEAR(detection.anchor_x, (detection.x1 + detection.x2) * 0.5F, 1e-5F);
    EXPECT_NEAR(detection.anchor_y, detection.y2, 1e-6F);
  }
}
