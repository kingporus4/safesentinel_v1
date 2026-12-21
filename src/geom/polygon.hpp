#pragma once

#include <span>
#include <vector>

#include <opencv2/core/mat.hpp>

namespace sentinel::geom {

struct Point {
  float x = 0.0F;
  float y = 0.0F;
};

using Polygon = std::vector<Point>;

// Ray casting with the boundary counted as inside (Section 8.5). Points are
// compared on a 1e5 integer grid to avoid floating boundary issues.
bool point_in_polygon(const Point& point, std::span<const Point> polygon);

// Absolute shoelace area in squared coordinate units.
double polygon_area(std::span<const Point> polygon);

// Rasterizes the union of normalized polygons into a CV_8U mask (255 inside,
// 0 outside) of size width x height. Each pixel is sampled at its center with
// point_in_polygon. `margin_px` dilates the union mask with a square kernel of
// size (2 * margin_px + 1).
cv::Mat rasterize_union_mask(int width, int height, const std::vector<Polygon>& polygons,
                             int margin_px = 0);

}  // namespace sentinel::geom
