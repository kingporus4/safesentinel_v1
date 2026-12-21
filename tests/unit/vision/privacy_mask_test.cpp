#include "vision/privacy_mask.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

using sentinel::vision::apply_privacy_masks;
using sentinel::vision::PrivacyMaskDefinition;
using sentinel::vision::PrivacyMaskStage;
using sentinel::vision::privacy_masked_copy;

namespace {

cv::Mat make_frame() {
  return cv::Mat(100, 100, CV_8UC3, cv::Scalar(10, 20, 30));
}

PrivacyMaskDefinition square_mask(std::string id, float x1, float y1, float x2, float y2,
                                  bool analysis, bool evidence) {
  PrivacyMaskDefinition mask;
  mask.id = std::move(id);
  mask.polygon = {{x1, y1}, {x2, y1}, {x2, y2}, {x1, y2}};
  mask.exclude_from_analysis = analysis;
  mask.exclude_from_evidence = evidence;
  return mask;
}

bool is_original(const cv::Mat& frame, int x, int y) {
  const cv::Vec3b pixel = frame.at<cv::Vec3b>(y, x);
  return pixel[0] == 10 && pixel[1] == 20 && pixel[2] == 30;
}

bool is_masked(const cv::Mat& frame, int x, int y) {
  const cv::Vec3b pixel = frame.at<cv::Vec3b>(y, x);
  return pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0;
}

}  // namespace

TEST(PrivacyMaskTest, AppliesMasksSelectedForTheStage) {
  const std::vector<PrivacyMaskDefinition> masks{
      square_mask("analysis_only", 0.2F, 0.2F, 0.6F, 0.6F, true, false),
      square_mask("both", 0.5F, 0.5F, 0.9F, 0.9F, true, true),
      square_mask("evidence_only", 0.0F, 0.0F, 0.1F, 0.1F, false, true),
  };

  cv::Mat analysis = make_frame();
  apply_privacy_masks(analysis, masks, PrivacyMaskStage::analysis);
  EXPECT_TRUE(is_masked(analysis, 30, 30));
  EXPECT_TRUE(is_masked(analysis, 70, 70));
  EXPECT_TRUE(is_original(analysis, 95, 95));
  EXPECT_TRUE(is_original(analysis, 2, 2));  // evidence-only mask untouched

  cv::Mat evidence = make_frame();
  apply_privacy_masks(evidence, masks, PrivacyMaskStage::evidence);
  EXPECT_TRUE(is_original(evidence, 30, 30));  // analysis-only mask untouched
  EXPECT_TRUE(is_masked(evidence, 70, 70));
  EXPECT_TRUE(is_masked(evidence, 2, 2));
  EXPECT_TRUE(is_original(evidence, 95, 95));
}

TEST(PrivacyMaskTest, ClipsPolygonToFrameEdges) {
  const std::vector<PrivacyMaskDefinition> masks{
      square_mask("corner", 0.5F, 0.5F, 1.0F, 1.0F, true, true)};
  cv::Mat frame = make_frame();
  apply_privacy_masks(frame, masks, PrivacyMaskStage::analysis);
  EXPECT_TRUE(is_masked(frame, 50, 50));
  EXPECT_TRUE(is_masked(frame, 99, 99));
  EXPECT_TRUE(is_original(frame, 49, 99));
  EXPECT_TRUE(is_original(frame, 0, 0));
}

TEST(PrivacyMaskTest, IgnoresDegeneratePolygonsAndEmptySelections) {
  const std::vector<PrivacyMaskDefinition> masks{
      square_mask("degenerate", 0.0F, 0.0F, 1.0F, 1.0F, true, true),
  };
  std::vector<PrivacyMaskDefinition> with_degenerate = masks;
  with_degenerate[0].polygon = {{0.1F, 0.1F}, {0.9F, 0.9F}};
  cv::Mat frame = make_frame();
  apply_privacy_masks(frame, with_degenerate, PrivacyMaskStage::analysis);
  EXPECT_TRUE(is_original(frame, 50, 50));

  apply_privacy_masks(frame, {}, PrivacyMaskStage::evidence);
  EXPECT_TRUE(is_original(frame, 50, 50));
}

TEST(PrivacyMaskTest, MaskedCopyLeavesSourceUntouchedAndValidatesInput) {
  const std::vector<PrivacyMaskDefinition> masks{
      square_mask("both", 0.2F, 0.2F, 0.8F, 0.8F, true, true)};
  const cv::Mat source = make_frame();
  const cv::Mat masked = privacy_masked_copy(source, masks, PrivacyMaskStage::analysis);
  EXPECT_TRUE(is_original(source, 50, 50));
  EXPECT_TRUE(is_masked(masked, 50, 50));
  EXPECT_TRUE(is_original(masked, 5, 5));

  cv::Mat empty;
  EXPECT_THROW(apply_privacy_masks(empty, masks, PrivacyMaskStage::analysis),
               std::invalid_argument);
  cv::Mat gray(10, 10, CV_8UC1);
  EXPECT_THROW(apply_privacy_masks(gray, masks, PrivacyMaskStage::analysis),
               std::invalid_argument);
}
