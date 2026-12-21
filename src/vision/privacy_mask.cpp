#include "vision/privacy_mask.hpp"

#include <cmath>
#include <stdexcept>
#include <vector>

#include <opencv2/imgproc.hpp>

namespace sentinel::vision {
namespace {

bool selected_for_stage(const PrivacyMaskDefinition& mask, PrivacyMaskStage stage) {
  return stage == PrivacyMaskStage::analysis ? mask.exclude_from_analysis
                                             : mask.exclude_from_evidence;
}

}  // namespace

void apply_privacy_masks(cv::Mat& bgr, const std::vector<PrivacyMaskDefinition>& masks,
                         PrivacyMaskStage stage) {
  if (bgr.empty() || bgr.type() != CV_8UC3) {
    throw std::invalid_argument("apply_privacy_masks requires a non-empty CV_8UC3 frame");
  }
  for (const PrivacyMaskDefinition& mask : masks) {
    if (!selected_for_stage(mask, stage) || mask.polygon.size() < 3) {
      continue;
    }
    std::vector<cv::Point> points;
    points.reserve(mask.polygon.size());
    for (const geom::Point& point : mask.polygon) {
      const int px = static_cast<int>(std::lround(static_cast<double>(point.x) * bgr.cols));
      const int py = static_cast<int>(std::lround(static_cast<double>(point.y) * bgr.rows));
      points.emplace_back(px, py);
    }
    const std::vector<std::vector<cv::Point>> polygons{points};
    cv::fillPoly(bgr, polygons, cv::Scalar::all(0), cv::LINE_8);
  }
}

cv::Mat privacy_masked_copy(const cv::Mat& bgr, const std::vector<PrivacyMaskDefinition>& masks,
                            PrivacyMaskStage stage) {
  cv::Mat copy = bgr.clone();
  apply_privacy_masks(copy, masks, stage);
  return copy;
}

}  // namespace sentinel::vision
