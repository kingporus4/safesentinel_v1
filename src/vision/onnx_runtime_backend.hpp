#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <onnxruntime_cxx_api.h>
#include <opencv2/core/mat.hpp>

#include "vision/detector_backend.hpp"
#include "vision/detector_model.hpp"

namespace sentinel::vision {

// ONNX Runtime detector backend for one shared DetectorModel (Section 6.4).
// Each instance owns its preprocessor buffer and is used by one inference
// worker: preprocess -> Session::Run (shared, thread-safe) -> adapter decode.
// Non-finite outputs drop the frame and increment decode_errors().
class OnnxRuntimeBackend final : public IDetectorBackend {
 public:
  explicit OnnxRuntimeBackend(std::shared_ptr<DetectorModel> model);

  [[nodiscard]] std::vector<Detection> detect(const cv::Mat& frame) override;

  [[nodiscard]] std::uint64_t decode_errors() const noexcept { return decode_errors_; }
  [[nodiscard]] std::uint64_t inference_count() const noexcept { return inference_count_; }
  [[nodiscard]] const DetectorModel& model() const noexcept { return *model_; }

 private:
  std::shared_ptr<DetectorModel> model_;
  LetterboxPreprocessor preprocessor_;
  Ort::MemoryInfo memory_info_;
  std::vector<const char*> input_names_;
  std::vector<const char*> output_names_;
  std::int64_t target_sizes_[2] = {0, 0};
  std::uint64_t decode_errors_ = 0;
  std::uint64_t inference_count_ = 0;
};

}  // namespace sentinel::vision
