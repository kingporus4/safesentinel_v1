#include "vision/preprocess.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <stdexcept>

#include <opencv2/core.hpp>

using sentinel::vision::ColorOrder;
using sentinel::vision::LetterboxPreprocessor;
using sentinel::vision::Normalization;
using sentinel::vision::PreprocessMeta;
using sentinel::vision::PreprocessSpec;
using sentinel::vision::TensorLayout;

namespace {

cv::Mat solid_bgr(int width, int height, cv::Vec3b color) {
  return cv::Mat(height, width, CV_8UC3, cv::Scalar(color[0], color[1], color[2]));
}

const float* index_nchw(const float* tensor, int channels, int height, int width, int c, int y,
                        int x) {
  (void)channels;
  return &tensor[static_cast<std::size_t>(c) * height * width +
                 static_cast<std::size_t>(y) * width + x];
}

}  // namespace

TEST(LetterboxPreprocessorTest, RejectsInvalidSpecs) {
  PreprocessSpec small;
  small.input_width = 8;
  EXPECT_THROW(LetterboxPreprocessor{small}, std::invalid_argument);

  PreprocessSpec wide;
  wide.input_height = 5000;
  EXPECT_THROW(LetterboxPreprocessor{wide}, std::invalid_argument);

  LetterboxPreprocessor preprocessor(PreprocessSpec{});
  cv::Mat gray(10, 10, CV_8UC1);
  PreprocessMeta meta;
  EXPECT_THROW(preprocessor.preprocess(gray, meta), std::invalid_argument);
  EXPECT_THROW(preprocessor.preprocess(cv::Mat{}, meta), std::invalid_argument);
}

TEST(LetterboxPreprocessorTest, ComputesLetterboxMeta) {
  PreprocessSpec spec;
  LetterboxPreprocessor preprocessor(spec);
  PreprocessMeta meta;

  preprocessor.preprocess(solid_bgr(160, 90, {10, 20, 30}), meta);
  EXPECT_EQ(meta.source_width, 160);
  EXPECT_EQ(meta.source_height, 90);
  EXPECT_EQ(meta.input_width, 640);
  EXPECT_EQ(meta.input_height, 640);
  EXPECT_FLOAT_EQ(meta.scale, 4.0F);
  EXPECT_FLOAT_EQ(meta.pad_x, 0.0F);
  EXPECT_FLOAT_EQ(meta.pad_y, 140.0F);

  // Portrait source: height-limited letterbox with side bars.
  preprocessor.preprocess(solid_bgr(300, 600, {0, 0, 0}), meta);
  EXPECT_EQ(meta.source_width, 300);
  EXPECT_EQ(meta.source_height, 600);
  EXPECT_NEAR(meta.scale, 640.0F / 600.0F, 1e-6F);
  EXPECT_FLOAT_EQ(meta.pad_y, 0.0F);
  EXPECT_FLOAT_EQ(meta.pad_x, 160.0F);
}

TEST(LetterboxPreprocessorTest, ConvertsBgrToRgbScale01Nchw) {
  PreprocessSpec spec;
  spec.input_width = 32;
  spec.input_height = 32;
  spec.color_order = ColorOrder::rgb;
  spec.normalization = Normalization::scale_0_1;
  spec.layout = TensorLayout::nchw;
  LetterboxPreprocessor preprocessor(spec);
  cv::Mat frame = solid_bgr(32, 32, {10, 20, 30});
  frame.at<cv::Vec3b>(5, 7) = cv::Vec3b{1, 2, 3};

  PreprocessMeta meta;
  const float* tensor = preprocessor.preprocess(frame, meta);
  ASSERT_EQ(preprocessor.tensor_elements(), 3U * 32U * 32U);
  EXPECT_EQ(meta.pad_x, 0.0F);
  EXPECT_EQ(meta.pad_y, 0.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 0, 0, 0), 30.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 1, 0, 0), 20.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 2, 0, 0), 10.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 0, 5, 7), 3.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 1, 5, 7), 2.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(tensor, 3, 32, 32, 2, 5, 7), 1.0F / 255.0F);
}

TEST(LetterboxPreprocessorTest, HonorsBgrOrderImagenetAndNhwc) {
  PreprocessSpec spec;
  spec.input_width = 32;
  spec.input_height = 32;
  spec.color_order = ColorOrder::rgb;
  spec.normalization = Normalization::imagenet;
  spec.layout = TensorLayout::nhwc;
  LetterboxPreprocessor preprocessor(spec);
  cv::Mat frame = solid_bgr(32, 32, {0, 128, 255});

  PreprocessMeta meta;
  const float* tensor = preprocessor.preprocess(frame, meta);
  const float r = (1.0F - 0.485F) / 0.229F;
  const float g = (128.0F / 255.0F - 0.456F) / 0.224F;
  const float b = (0.0F - 0.406F) / 0.225F;
  EXPECT_NEAR(tensor[0], r, 1e-5F);
  EXPECT_NEAR(tensor[1], g, 1e-5F);
  EXPECT_NEAR(tensor[2], b, 1e-5F);
  const std::size_t last = (32U * 32U - 1U) * 3U;
  EXPECT_NEAR(tensor[last], r, 1e-5F);
  EXPECT_NEAR(tensor[last + 1], g, 1e-5F);
  EXPECT_NEAR(tensor[last + 2], b, 1e-5F);

  PreprocessSpec bgr_spec = spec;
  bgr_spec.color_order = ColorOrder::bgr;
  bgr_spec.normalization = Normalization::scale_0_1;
  LetterboxPreprocessor bgr_preprocessor(bgr_spec);
  const float* bgr_tensor = bgr_preprocessor.preprocess(frame, meta);
  EXPECT_FLOAT_EQ(bgr_tensor[0], 0.0F);
  EXPECT_FLOAT_EQ(bgr_tensor[1], 128.0F / 255.0F);
  EXPECT_FLOAT_EQ(bgr_tensor[2], 1.0F);
}

TEST(LetterboxPreprocessorTest, PadsWithConfiguredGrayValueAndReusesBuffer) {
  PreprocessSpec spec;
  spec.input_width = 32;
  spec.input_height = 32;
  spec.pad_value = 114;
  LetterboxPreprocessor preprocessor(spec);
  cv::Mat wide = solid_bgr(32, 16, {10, 20, 30});

  PreprocessMeta meta;
  const float* first = preprocessor.preprocess(wide, meta);
  EXPECT_FLOAT_EQ(meta.scale, 1.0F);
  EXPECT_FLOAT_EQ(meta.pad_x, 0.0F);
  EXPECT_FLOAT_EQ(meta.pad_y, 8.0F);
  // Top row is padding gray 114.
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 0, 0, 0), 114.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 1, 0, 5), 114.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 2, 0, 31), 114.0F / 255.0F);
  // First content row sits at pad_y=8.
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 0, 8, 0), 30.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 1, 8, 0), 20.0F / 255.0F);
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 2, 8, 0), 10.0F / 255.0F);
  // Bottom rows (y >= 24) are padding again.
  EXPECT_FLOAT_EQ(*index_nchw(first, 3, 32, 32, 0, 24, 0), 114.0F / 255.0F);

  cv::Mat square = solid_bgr(32, 32, {1, 2, 3});
  const float* second = preprocessor.preprocess(square, meta);
  EXPECT_EQ(first, second);
  EXPECT_FLOAT_EQ(meta.pad_y, 0.0F);
  EXPECT_FLOAT_EQ(*index_nchw(second, 3, 32, 32, 0, 0, 0), 3.0F / 255.0F);
}
