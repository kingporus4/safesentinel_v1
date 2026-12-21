#include "geom/polygon.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

#include <opencv2/imgproc.hpp>

namespace sentinel::geom {
namespace {

constexpr double kGridScale = 100000.0;

std::int64_t grid_coord(float value) {
  return static_cast<std::int64_t>(std::llround(static_cast<double>(value) * kGridScale));
}

}  // namespace

bool point_in_polygon(const Point& point, std::span<const Point> polygon) {
  const std::size_t count = polygon.size();
  if (count < 3) {
    return false;
  }
  const std::int64_t px = grid_coord(point.x);
  const std::int64_t py = grid_coord(point.y);
  std::vector<std::int64_t> xs(count);
  std::vector<std::int64_t> ys(count);
  for (std::size_t i = 0; i < count; ++i) {
    xs[i] = grid_coord(polygon[i].x);
    ys[i] = grid_coord(polygon[i].y);
  }
  // Boundary counts as inside.
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t j = (i + count - 1) % count;
    const std::int64_t ax = xs[j];
    const std::int64_t ay = ys[j];
    const std::int64_t bx = xs[i];
    const std::int64_t by = ys[i];
    const std::int64_t cross = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
    if (cross != 0) {
      continue;
    }
    if (px < std::min(ax, bx) || px > std::max(ax, bx) || py < std::min(ay, by) ||
        py > std::max(ay, by)) {
      continue;
    }
    return true;
  }
  bool inside = false;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t j = (i + count - 1) % count;
    const double xi = static_cast<double>(xs[i]);
    const double yi = static_cast<double>(ys[i]);
    const double xj = static_cast<double>(xs[j]);
    const double yj = static_cast<double>(ys[j]);
    if ((yi > static_cast<double>(py)) != (yj > static_cast<double>(py))) {
      const double x_intersection = xi + (static_cast<double>(py) - yi) * (xj - xi) / (yj - yi);
      if (static_cast<double>(px) < x_intersection) {
        inside = !inside;
      }
    }
  }
  return inside;
}

double polygon_area(std::span<const Point> polygon) {
  const std::size_t count = polygon.size();
  if (count < 3) {
    return 0.0;
  }
  double twice_area = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const std::size_t j = (i + 1) % count;
    twice_area += static_cast<double>(polygon[i].x) * static_cast<double>(polygon[j].y) -
                  static_cast<double>(polygon[j].x) * static_cast<double>(polygon[i].y);
  }
  return std::abs(twice_area) * 0.5;
}

cv::Mat rasterize_union_mask(int width, int height, const std::vector<Polygon>& polygons,
                             int margin_px) {
  cv::Mat mask = cv::Mat::zeros(height, width, CV_8U);
  if (width <= 0 || height <= 0 || polygons.empty()) {
    return mask;
  }
  for (int y = 0; y < height; ++y) {
    auto* row = mask.ptr<std::uint8_t>(y);
    const float ny = (static_cast<float>(y) + 0.5F) / static_cast<float>(height);
    for (int x = 0; x < width; ++x) {
      const float nx = (static_cast<float>(x) + 0.5F) / static_cast<float>(width);
      const Point center{nx, ny};
      for (const Polygon& polygon : polygons) {
        if (point_in_polygon(center, polygon)) {
          row[x] = 255;
          break;
        }
      }
    }
  }
  if (margin_px > 0) {
    const int kernel_size = 2 * margin_px + 1;
    const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, cv::Size(kernel_size, kernel_size));
    cv::dilate(mask, mask, kernel);
  }
  return mask;
}

}  // namespace sentinel::geom
