#include "vision/model_adapters.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace sentinel::vision {
namespace {

// Maps a model-input pixel box (xyxy) back through the letterbox transform to
// normalized source-frame coordinates, clamping to [0,1] and dropping degenerate
// boxes (Section 8.2).
bool map_model_box(const PreprocessMeta& meta, float px1, float py1, float px2, float py2,
                   Detection& out) {
  if (!(meta.scale > 0.0F) || meta.source_width <= 0 || meta.source_height <= 0 ||
      meta.input_width <= 0 || meta.input_height <= 0) {
    return false;
  }
  if (!std::isfinite(px1) || !std::isfinite(py1) || !std::isfinite(px2) || !std::isfinite(py2)) {
    return false;
  }
  const auto norm_x = [&meta](float px) {
    const double value =
        (static_cast<double>(px) - static_cast<double>(meta.pad_x)) / static_cast<double>(meta.scale) /
        static_cast<double>(meta.source_width);
    return static_cast<float>(std::clamp(value, 0.0, 1.0));
  };
  const auto norm_y = [&meta](float py) {
    const double value =
        (static_cast<double>(py) - static_cast<double>(meta.pad_y)) / static_cast<double>(meta.scale) /
        static_cast<double>(meta.source_height);
    return static_cast<float>(std::clamp(value, 0.0, 1.0));
  };
  const float x1 = norm_x(px1);
  const float y1 = norm_y(py1);
  const float x2 = norm_x(px2);
  const float y2 = norm_y(py2);
  if (!(x2 > x1) || !(y2 > y1)) {
    return false;
  }
  out.x1 = x1;
  out.y1 = y1;
  out.x2 = x2;
  out.y2 = y2;
  return true;
}

float intersection_over_union(const Detection& a, const Detection& b) {
  const float ix1 = std::max(a.x1, b.x1);
  const float iy1 = std::max(a.y1, b.y1);
  const float ix2 = std::min(a.x2, b.x2);
  const float iy2 = std::min(a.y2, b.y2);
  const float iw = ix2 - ix1;
  const float ih = iy2 - iy1;
  if (iw <= 0.0F || ih <= 0.0F) {
    return 0.0F;
  }
  const float intersection = iw * ih;
  const float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
  const float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
  const float union_area = area_a + area_b - intersection;
  return union_area > 0.0F ? intersection / union_area : 0.0F;
}

}  // namespace

float AdapterSettings::confidence_threshold(const std::string& class_name) const {
  const auto it = confidence_by_class.find(class_name);
  return it == confidence_by_class.end() ? confidence_default : it->second;
}

float AdapterSettings::min_box_width(const std::string& class_name) const {
  const auto it = min_box_width_by_class.find(class_name);
  return it == min_box_width_by_class.end() ? min_box_width_default : it->second;
}

std::vector<Detection> class_agnostic_nms(std::vector<Detection> detections, float iou_threshold,
                                          std::size_t max_detections) {
  std::stable_sort(detections.begin(), detections.end(),
                   [](const Detection& a, const Detection& b) { return a.score > b.score; });
  std::vector<Detection> kept;
  kept.reserve(std::min(detections.size(), max_detections));
  for (const Detection& candidate : detections) {
    if (kept.size() >= max_detections) {
      break;
    }
    bool suppressed = false;
    for (const Detection& existing : kept) {
      if (intersection_over_union(existing, candidate) > iou_threshold) {
        suppressed = true;
        break;
      }
    }
    if (!suppressed) {
      kept.push_back(candidate);
    }
  }
  return kept;
}

DfineAdapter::DfineAdapter(AdapterSettings settings) : settings_(std::move(settings)) {}

std::vector<Detection> DfineAdapter::decode(const std::vector<Ort::Value>& outputs,
                                            const PreprocessMeta& meta) const {
  std::vector<Detection> detections;
  if (outputs.size() < 3) {
    return detections;
  }
  const Ort::Value& labels_value = outputs[0];
  const Ort::Value& boxes_value = outputs[1];
  const Ort::Value& scores_value = outputs[2];
  if (!labels_value.IsTensor() || !boxes_value.IsTensor() || !scores_value.IsTensor()) {
    return detections;
  }
  const auto labels_type = labels_value.GetTensorTypeAndShapeInfo();
  const auto boxes_type = boxes_value.GetTensorTypeAndShapeInfo();
  const auto scores_type = scores_value.GetTensorTypeAndShapeInfo();
  if (labels_type.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 ||
      boxes_type.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
      scores_type.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
    return detections;
  }
  const auto labels_shape = labels_type.GetShape();
  const auto boxes_shape = boxes_type.GetShape();
  const auto scores_shape = scores_type.GetShape();
  if (labels_shape.size() != 2 || labels_shape[0] != 1 || scores_shape.size() != 2 ||
      scores_shape[0] != 1 || boxes_shape.size() != 3 || boxes_shape[0] != 1 ||
      boxes_shape[2] != 4) {
    return detections;
  }
  const std::int64_t count = labels_shape[1];
  if (count <= 0 || boxes_shape[1] != count || scores_shape[1] != count) {
    return detections;
  }
  const std::int64_t* labels = labels_value.GetTensorData<std::int64_t>();
  const float* boxes = boxes_value.GetTensorData<float>();
  const float* scores = scores_value.GetTensorData<float>();
  const auto total = static_cast<std::size_t>(count);
  detections.reserve(std::min<std::size_t>(total, 64U));
  for (std::size_t i = 0; i < total; ++i) {
    const float score = scores[i];
    if (!std::isfinite(score)) {
      continue;
    }
    const int class_id = static_cast<int>(labels[i]);
    const auto class_it = settings_.class_map.find(class_id);
    if (class_it == settings_.class_map.end()) {
      continue;
    }
    const std::string& class_name = class_it->second;
    if (score < settings_.confidence_threshold(class_name)) {
      continue;
    }
    const float* box = boxes + i * 4U;
    Detection detection;
    if (!map_model_box(meta, box[0], box[1], box[2], box[3], detection)) {
      continue;
    }
    if ((detection.x2 - detection.x1) < settings_.min_box_width(class_name)) {
      continue;
    }
    detection.class_id = class_id;
    detection.class_name = class_name;
    detection.score = score;
    detection.anchor_x = (detection.x1 + detection.x2) * 0.5F;
    detection.anchor_y = detection.y2;
    detections.push_back(std::move(detection));
  }
  std::stable_sort(detections.begin(), detections.end(),
                   [](const Detection& a, const Detection& b) { return a.score > b.score; });
  return detections;
}

YoloV8Adapter::YoloV8Adapter(AdapterSettings settings, NmsOptions nms)
    : settings_(std::move(settings)), nms_(nms) {}

std::vector<Detection> YoloV8Adapter::decode(const std::vector<Ort::Value>& outputs,
                                             const PreprocessMeta& meta) const {
  std::vector<Detection> candidates;
  if (outputs.empty() || !outputs[0].IsTensor()) {
    return candidates;
  }
  const auto info = outputs[0].GetTensorTypeAndShapeInfo();
  if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
    return candidates;
  }
  const auto shape = info.GetShape();
  if (shape.size() != 3 || shape[0] != 1 || shape[1] <= 0 || shape[2] <= 0) {
    return candidates;
  }
  const bool channels_first = shape[1] <= shape[2];
  const std::int64_t channels = channels_first ? shape[1] : shape[2];
  const std::int64_t anchors = channels_first ? shape[2] : shape[1];
  const std::int64_t class_count = channels - 4;
  if (class_count <= 0) {
    return candidates;
  }
  const float* data = outputs[0].GetTensorData<float>();
  const auto value_at = [&](std::int64_t channel, std::int64_t anchor) {
    if (channels_first) {
      return data[channel * anchors + anchor];
    }
    return data[anchor * channels + channel];
  };
  for (std::int64_t anchor = 0; anchor < anchors; ++anchor) {
    const float cx = value_at(0, anchor);
    const float cy = value_at(1, anchor);
    const float w = value_at(2, anchor);
    const float h = value_at(3, anchor);
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(w) || !std::isfinite(h)) {
      continue;
    }
    int best_class = -1;
    float best_score = 0.0F;
    for (std::int64_t c = 0; c < class_count; ++c) {
      const float score = value_at(4 + c, anchor);
      if (std::isfinite(score) && score > best_score) {
        best_score = score;
        best_class = static_cast<int>(c);
      }
    }
    if (best_class < 0) {
      continue;
    }
    const auto class_it = settings_.class_map.find(best_class);
    if (class_it == settings_.class_map.end()) {
      continue;
    }
    const std::string& class_name = class_it->second;
    if (best_score < settings_.confidence_threshold(class_name)) {
      continue;
    }
    Detection detection;
    if (!map_model_box(meta, cx - w * 0.5F, cy - h * 0.5F, cx + w * 0.5F, cy + h * 0.5F,
                       detection)) {
      continue;
    }
    if ((detection.x2 - detection.x1) < settings_.min_box_width(class_name)) {
      continue;
    }
    detection.class_id = best_class;
    detection.class_name = class_name;
    detection.score = best_score;
    detection.anchor_x = (detection.x1 + detection.x2) * 0.5F;
    detection.anchor_y = detection.y2;
    candidates.push_back(std::move(detection));
  }
  return class_agnostic_nms(std::move(candidates), nms_.iou_threshold, nms_.max_detections);
}

GenericNmsAdapter::GenericNmsAdapter(AdapterSettings settings, NmsOptions nms)
    : settings_(std::move(settings)), nms_(nms) {}

std::vector<Detection> GenericNmsAdapter::decode(const std::vector<Ort::Value>& outputs,
                                                 const PreprocessMeta& meta) const {
  std::vector<Detection> candidates;
  if (outputs.empty() || !outputs[0].IsTensor()) {
    return candidates;
  }
  const auto info = outputs[0].GetTensorTypeAndShapeInfo();
  if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
    return candidates;
  }
  const auto shape = info.GetShape();
  if (shape.size() != 2 || shape[1] != 6 || shape[0] <= 0) {
    return candidates;
  }
  const float* data = outputs[0].GetTensorData<float>();
  const auto rows = static_cast<std::size_t>(shape[0]);
  for (std::size_t row = 0; row < rows; ++row) {
    const float* entry = data + row * 6U;
    const float score = entry[4];
    const float raw_class = entry[5];
    if (!std::isfinite(score) || !std::isfinite(raw_class)) {
      continue;
    }
    const int class_id = static_cast<int>(std::lround(raw_class));
    const auto class_it = settings_.class_map.find(class_id);
    if (class_it == settings_.class_map.end()) {
      continue;
    }
    const std::string& class_name = class_it->second;
    if (score < settings_.confidence_threshold(class_name)) {
      continue;
    }
    Detection detection;
    if (!map_model_box(meta, entry[0], entry[1], entry[2], entry[3], detection)) {
      continue;
    }
    if ((detection.x2 - detection.x1) < settings_.min_box_width(class_name)) {
      continue;
    }
    detection.class_id = class_id;
    detection.class_name = class_name;
    detection.score = score;
    detection.anchor_x = (detection.x1 + detection.x2) * 0.5F;
    detection.anchor_y = detection.y2;
    candidates.push_back(std::move(detection));
  }
  return class_agnostic_nms(std::move(candidates), nms_.iou_threshold, nms_.max_detections);
}

}  // namespace sentinel::vision
