#include "track/hungarian.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <vector>

namespace sentinel::track {

std::vector<int> maximize_assignment(const std::vector<std::vector<double>>& weights) {
  const std::size_t rows = weights.size();
  if (rows == 0) {
    return {};
  }
  const std::size_t cols = weights.front().size();
  std::vector<int> result(rows, -1);
  if (cols == 0) {
    return result;
  }

  // Minimization Hungarian on a zero-padded square cost matrix (cost = -weight).
  const std::size_t n = std::max(rows, cols);
  const double infinity = std::numeric_limits<double>::max() / 4.0;
  std::vector<double> u(n + 1, 0.0);
  std::vector<double> v(n + 1, 0.0);
  std::vector<int> p(n + 1, 0);
  std::vector<int> way(n + 1, 0);
  const auto cost = [&weights, rows, cols](std::size_t row, std::size_t col) {
    if (row < rows && col < cols) {
      return -weights[row][col];
    }
    return 0.0;
  };

  for (std::size_t i = 1; i <= n; ++i) {
    p[0] = static_cast<int>(i);
    std::size_t j0 = 0;
    std::vector<double> minv(n + 1, infinity);
    std::vector<char> used(n + 1, 0);
    do {
      used[j0] = 1;
      const std::size_t i0 = static_cast<std::size_t>(p[j0]);
      std::size_t j1 = 0;
      double delta = infinity;
      for (std::size_t j = 1; j <= n; ++j) {
        if (used[j] != 0) {
          continue;
        }
        const double current = cost(i0 - 1, j - 1) - u[i0] - v[j];
        if (current < minv[j]) {
          minv[j] = current;
          way[j] = static_cast<int>(j0);
        }
        if (minv[j] < delta) {
          delta = minv[j];
          j1 = j;
        }
      }
      for (std::size_t j = 0; j <= n; ++j) {
        if (used[j] != 0) {
          u[static_cast<std::size_t>(p[j])] += delta;
          v[j] -= delta;
        } else {
          minv[j] -= delta;
        }
      }
      j0 = j1;
    } while (p[j0] != 0);
    do {
      const std::size_t j1 = static_cast<std::size_t>(way[j0]);
      p[j0] = p[j1];
      j0 = j1;
    } while (j0 != 0);
  }

  // p[column] = row (1-indexed); invert to row -> column.
  for (std::size_t column = 1; column <= n; ++column) {
    const int row = p[column];
    if (row <= 0) {
      continue;
    }
    const auto row_index = static_cast<std::size_t>(row - 1);
    if (row_index < rows && column - 1 < cols) {
      result[row_index] = static_cast<int>(column - 1);
    }
  }
  return result;
}

}  // namespace sentinel::track
