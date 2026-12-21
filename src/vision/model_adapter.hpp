#pragma once

#include <vector>

#include <onnxruntime_cxx_api.h>

#include "vision/detection.hpp"

namespace sentinel::vision {

// Geometry needed to map model-space boxes back to normalized original-frame
// coordinates (Section 6.4 preprocessing).
struct PreprocessMeta {
  int source_width = 0;
  int source_height = 0;
  int input_width = 0;
  int input_height = 0;
  float scale = 1.0F;  // uniform resize factor applied to the source frame
  float pad_x = 0.0F;  // letterbox padding in model-input pixels
  float pad_y = 0.0F;
};

// Per-family decoder (DfineAdapter, YoloV8Adapter, GenericNmsAdapter).
// Phase 2 header: requires ONNX Runtime C++ API, so it is not part of the
// Phase 0 build.
class IModelAdapter {
 public:
  virtual ~IModelAdapter() = default;
  IModelAdapter(const IModelAdapter&) = delete;
  IModelAdapter& operator=(const IModelAdapter&) = delete;

  [[nodiscard]] virtual std::vector<Detection> decode(
      const std::vector<Ort::Value>& outputs, const PreprocessMeta& meta) const = 0;

 protected:
  IModelAdapter() = default;
};

}  // namespace sentinel::vision
