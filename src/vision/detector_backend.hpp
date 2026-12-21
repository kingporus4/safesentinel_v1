#pragma once

#include <vector>

#include <opencv2/core/mat.hpp>

#include "vision/detection.hpp"

namespace sentinel::vision {

// Backend contract (Section 6.4): runs one loaded detector on a BGR frame.
// Phase 2 header: requires OpenCV core, so it is not part of the Phase 0 build.
// Implementations (OnnxRuntimeBackend) are used only by inference workers;
// each worker owns its own buffers and shares no mutable adapter state.
class IDetectorBackend {
 public:
  virtual ~IDetectorBackend() = default;
  IDetectorBackend(const IDetectorBackend&) = delete;
  IDetectorBackend& operator=(const IDetectorBackend&) = delete;

  [[nodiscard]] virtual std::vector<Detection> detect(const cv::Mat& frame) = 0;

 protected:
  IDetectorBackend() = default;
};

}  // namespace sentinel::vision
