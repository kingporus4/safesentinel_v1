#pragma once

#include <algorithm>

namespace sentinel::track {

// Normalized xyxy box in [0,1] analysis-frame coordinates.
struct Box {
  float x1 = 0.0F;
  float y1 = 0.0F;
  float x2 = 0.0F;
  float y2 = 0.0F;

  [[nodiscard]] float width() const { return x2 - x1; }
  [[nodiscard]] float height() const { return y2 - y1; }
  [[nodiscard]] float center_x() const { return (x1 + x2) * 0.5F; }
  [[nodiscard]] float center_y() const { return (y1 + y2) * 0.5F; }
};

inline float box_iou(const Box& a, const Box& b) {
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
  const float area_a = a.width() * a.height();
  const float area_b = b.width() * b.height();
  const float union_area = area_a + area_b - intersection;
  return union_area > 0.0F ? intersection / union_area : 0.0F;
}

}  // namespace sentinel::track
