#pragma once

#include <string>
#include <vector>

#include <opencv2/core/mat.hpp>

#include "geom/polygon.hpp"

namespace sentinel::vision {

enum class PrivacyMaskStage { analysis, evidence };

struct PrivacyMaskDefinition {
  std::string id;
  geom::Polygon polygon;  // normalized [0,1] coordinates
  bool exclude_from_analysis = false;
  bool exclude_from_evidence = false;
};

// Renders opaque black masks over a CV_8UC3 frame in place for every mask
// selected by `stage`: exclude_from_analysis masks are applied to the analysis
// frame copy before the motion gate/detector; exclude_from_evidence masks are
// applied before evidence JPEG encoding (Sections 6.11, 11.5).
void apply_privacy_masks(cv::Mat& bgr, const std::vector<PrivacyMaskDefinition>& masks,
                         PrivacyMaskStage stage);

// Returns a copy of `bgr` with the selected privacy masks rendered; the source
// frame is not modified.
cv::Mat privacy_masked_copy(const cv::Mat& bgr, const std::vector<PrivacyMaskDefinition>& masks,
                            PrivacyMaskStage stage);

}  // namespace sentinel::vision
