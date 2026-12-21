#include "geom/homography.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace sentinel::geom {
namespace {

// Solves an n x n linear system A x = b (row-major A) with partial pivoting.
bool solve_linear(int n, std::vector<double> matrix, std::vector<double> rhs,
                  std::vector<double>& solution) {
  for (int col = 0; col < n; ++col) {
    int pivot = col;
    double best = std::abs(matrix[static_cast<std::size_t>(col * n + col)]);
    for (int row = col + 1; row < n; ++row) {
      const double candidate = std::abs(matrix[static_cast<std::size_t>(row * n + col)]);
      if (candidate > best) {
        best = candidate;
        pivot = row;
      }
    }
    if (best < 1e-12) {
      return false;
    }
    if (pivot != col) {
      for (int k = 0; k < n; ++k) {
        std::swap(matrix[static_cast<std::size_t>(col * n + k)],
                  matrix[static_cast<std::size_t>(pivot * n + k)]);
      }
      std::swap(rhs[static_cast<std::size_t>(col)], rhs[static_cast<std::size_t>(pivot)]);
    }
    const double divisor = matrix[static_cast<std::size_t>(col * n + col)];
    for (int k = col; k < n; ++k) {
      matrix[static_cast<std::size_t>(col * n + k)] /= divisor;
    }
    rhs[static_cast<std::size_t>(col)] /= divisor;
    for (int row = 0; row < n; ++row) {
      if (row == col) {
        continue;
      }
      const double factor = matrix[static_cast<std::size_t>(row * n + col)];
      if (factor == 0.0) {
        continue;
      }
      for (int k = col; k < n; ++k) {
        matrix[static_cast<std::size_t>(row * n + k)] -=
            factor * matrix[static_cast<std::size_t>(col * n + k)];
      }
      rhs[static_cast<std::size_t>(row)] -= factor * rhs[static_cast<std::size_t>(col)];
    }
  }
  solution = std::move(rhs);
  return true;
}

}  // namespace

std::optional<Homography> Homography::compute(const std::vector<Vec2>& image_points,
                                              const std::vector<Vec2>& world_points,
                                              double* reprojection_error) {
  if (image_points.size() != world_points.size() || image_points.size() < 4) {
    return std::nullopt;
  }
  // Solve for the 8 unknowns [h00 h01 h02 h10 h11 h12 h20 h21] with h22 = 1
  // using normal equations over all correspondences:
  //   X = (h00 x + h01 y + h02) - X (h20 x + h21 y)
  //   Y = (h10 x + h11 y + h12) - Y (h20 x + h21 y)
  std::vector<double> normal(8 * 8, 0.0);
  std::vector<double> rhs(8, 0.0);
  const auto accumulate = [&normal, &rhs](const std::array<double, 8>& row, double target) {
    for (std::size_t i = 0; i < 8; ++i) {
      rhs[i] += row[i] * target;
      for (std::size_t j = 0; j < 8; ++j) {
        normal[i * 8 + j] += row[i] * row[j];
      }
    }
  };
  const auto make_row = [](double x, double y, double world, bool for_x) {
    std::array<double, 8> row{};
    if (for_x) {
      row[0] = x;
      row[1] = y;
      row[2] = 1.0;
      row[6] = -world * x;
      row[7] = -world * y;
    } else {
      row[3] = x;
      row[4] = y;
      row[5] = 1.0;
      row[6] = -world * x;
      row[7] = -world * y;
    }
    return row;
  };
  for (std::size_t i = 0; i < image_points.size(); ++i) {
    const Vec2& image = image_points[i];
    const Vec2& world = world_points[i];
    accumulate(make_row(image.x, image.y, world.x, true), world.x);
    accumulate(make_row(image.x, image.y, world.y, false), world.y);
  }
  std::vector<double> solution;
  if (!solve_linear(8, normal, rhs, solution)) {
    return std::nullopt;
  }
  Homography homography;
  homography.h_ = {solution[0], solution[1], solution[2], solution[3], solution[4],
                   solution[5], solution[6], solution[7], 1.0};

  // Reprojection error over supplied correspondences.
  double squared_sum = 0.0;
  for (std::size_t i = 0; i < image_points.size(); ++i) {
    const Vec2& image = image_points[i];
    const double w = homography.h_[6] * image.x + homography.h_[7] * image.y + homography.h_[8];
    if (std::abs(w) < 1e-12) {
      return std::nullopt;
    }
    const double projected_x = (homography.h_[0] * image.x + homography.h_[1] * image.y +
                                homography.h_[2]) /
                               w;
    const double projected_y = (homography.h_[3] * image.x + homography.h_[4] * image.y +
                                homography.h_[5]) /
                               w;
    const double dx = projected_x - world_points[i].x;
    const double dy = projected_y - world_points[i].y;
    squared_sum += dx * dx + dy * dy;
  }
  homography.reprojection_error_ =
      std::sqrt(squared_sum / static_cast<double>(image_points.size()));
  if (reprojection_error != nullptr) {
    *reprojection_error = homography.reprojection_error_;
  }
  return homography;
}

std::optional<Vec2> Homography::project(const Vec2& image_point) const {
  const double w = h_[6] * image_point.x + h_[7] * image_point.y + h_[8];
  if (std::abs(w) < 1e-12) {
    return std::nullopt;
  }
  return Vec2{(h_[0] * image_point.x + h_[1] * image_point.y + h_[2]) / w,
              (h_[3] * image_point.x + h_[4] * image_point.y + h_[5]) / w};
}

std::optional<double> Homography::distance_m(const Vec2& first_image_point,
                                             const Vec2& second_image_point) const {
  const auto first = project(first_image_point);
  const auto second = project(second_image_point);
  if (!first.has_value() || !second.has_value()) {
    return std::nullopt;
  }
  return std::hypot(second->x - first->x, second->y - first->y);
}

}  // namespace sentinel::geom
