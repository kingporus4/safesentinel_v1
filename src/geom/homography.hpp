#pragma once

#include <array>
#include <optional>
#include <vector>

#include "geom/geometry.hpp"

namespace sentinel::geom {

// Ground-plane homography computed from >= 4 image/world point correspondences
// (Section 6.6 / Section 8.1). Image points are normalized [0,1] analysis-frame
// coordinates (matching the config schema); world points are meters on the
// calibrated ground plane. Mapping: world = (h00*x + h01*y + h02) / (h20*x +
// h21*y + h22), likewise for Y.
class Homography {
 public:
  // Fits the homography with DLT (linear least squares; exact for 4 points).
  // Returns std::nullopt for mismatched/insufficient inputs or degenerate
  // (collinear) point sets. `reprojection_error` receives the RMS world error
  // over the supplied correspondences when non-null.
  static std::optional<Homography> compute(const std::vector<Vec2>& image_points,
                                           const std::vector<Vec2>& world_points,
                                           double* reprojection_error = nullptr);

  // Projects a normalized image point to ground-plane meters. Returns nullopt
  // for points at infinity (w ~= 0).
  [[nodiscard]] std::optional<Vec2> project(const Vec2& image_point) const;

  // Metric ground distance between two normalized image points; nullopt when
  // either point cannot be projected.
  [[nodiscard]] std::optional<double> distance_m(const Vec2& first_image_point,
                                                 const Vec2& second_image_point) const;

  [[nodiscard]] double reprojection_error() const noexcept { return reprojection_error_; }
  [[nodiscard]] const std::array<double, 9>& matrix() const noexcept { return h_; }

 private:
  Homography() = default;

  std::array<double, 9> h_{};
  double reprojection_error_ = 0.0;
};

}  // namespace sentinel::geom
