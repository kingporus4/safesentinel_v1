#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include <onnxruntime_cxx_api.h>

#include "vision/detection.hpp"
#include "vision/model_adapter.hpp"

namespace sentinel::vision {

// Decode settings shared by all adapters (Section 6.4 / 8.2): class id mapping
// through the model manifest, per-class confidence thresholds and optional
// minimum normalized box width.
struct AdapterSettings {
  std::map<int, std::string> class_map;
  float confidence_default = 0.35F;
  std::map<std::string, float> confidence_by_class;
  float min_box_width_default = 0.0F;
  std::map<std::string, float> min_box_width_by_class;

  [[nodiscard]] float confidence_threshold(const std::string& class_name) const;
  [[nodiscard]] float min_box_width(const std::string& class_name) const;
};

struct NmsOptions {
  float iou_threshold = 0.45F;
  std::size_t max_detections = 300;
};

// Greedy class-agnostic NMS on normalized boxes (IoU > threshold suppresses).
std::vector<Detection> class_agnostic_nms(std::vector<Detection> detections,
                                          float iou_threshold, std::size_t max_detections);

// D-FINE family end-to-end detector (NMS-free). Expects outputs in model order:
// labels int64 [1,N], boxes float32 [1,N,4] xyxy in model-input pixels,
// scores float32 [1,N]. Boxes are un-letterboxed to normalized source-frame
// coordinates; unknown class ids, sub-threshold detections and tiny boxes are
// dropped (Section 8.2).
class DfineAdapter final : public IModelAdapter {
 public:
  explicit DfineAdapter(AdapterSettings settings);

  [[nodiscard]] std::vector<Detection> decode(const std::vector<Ort::Value>& outputs,
                                              const PreprocessMeta& meta) const override;
  [[nodiscard]] const AdapterSettings& settings() const noexcept { return settings_; }

 private:
  AdapterSettings settings_;
};

// YOLOv8 / v11 / v26 raw detection head (NMS required). Expects one float32
// output of shape [1, 4+nc, N] (channels first) or [1, N, 4+nc]; boxes are
// cxcywh in model-input pixels, class scores are already sigmoid-activated.
class YoloV8Adapter final : public IModelAdapter {
 public:
  YoloV8Adapter(AdapterSettings settings, NmsOptions nms = {});

  [[nodiscard]] std::vector<Detection> decode(const std::vector<Ort::Value>& outputs,
                                              const PreprocessMeta& meta) const override;
  [[nodiscard]] const AdapterSettings& settings() const noexcept { return settings_; }

 private:
  AdapterSettings settings_;
  NmsOptions nms_;
};

// Generic fallback for models exporting one float32 tensor [N, 6] with rows
// (x1, y1, x2, y2, score, class_id) in model-input pixels; NMS is required.
class GenericNmsAdapter final : public IModelAdapter {
 public:
  GenericNmsAdapter(AdapterSettings settings, NmsOptions nms = {});

  [[nodiscard]] std::vector<Detection> decode(const std::vector<Ort::Value>& outputs,
                                              const PreprocessMeta& meta) const override;
  [[nodiscard]] const AdapterSettings& settings() const noexcept { return settings_; }

 private:
  AdapterSettings settings_;
  NmsOptions nms_;
};

}  // namespace sentinel::vision
