#include "track/kalman.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace sentinel::track {
namespace {

using Covariance = std::array<double, 64>;

double& at(Covariance& matrix, int row, int col) {
  return matrix[static_cast<std::size_t>(row * 8 + col)];
}

std::array<double, 8> to_vector(const BoxState& state) {
  return {state.cx, state.cy, state.w, state.h, state.vcx, state.vcy, state.vw, state.vh};
}

BoxState from_vector(const std::array<double, 8>& values) {
  BoxState state;
  state.cx = static_cast<float>(values[0]);
  state.cy = static_cast<float>(values[1]);
  state.w = static_cast<float>(values[2]);
  state.h = static_cast<float>(values[3]);
  state.vcx = static_cast<float>(values[4]);
  state.vcy = static_cast<float>(values[5]);
  state.vw = static_cast<float>(values[6]);
  state.vh = static_cast<float>(values[7]);
  return state;
}

// Inverts a 4x4 matrix with partial pivoting; returns false when singular.
bool invert_4x4(const std::array<double, 16>& matrix, std::array<double, 16>& inverse) {
  std::array<double, 4 * 8> augmented{};
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      augmented[static_cast<std::size_t>(row * 8 + col)] =
          matrix[static_cast<std::size_t>(row * 4 + col)];
      augmented[static_cast<std::size_t>(row * 8 + 4 + col)] = row == col ? 1.0 : 0.0;
    }
  }
  for (int col = 0; col < 4; ++col) {
    int pivot = col;
    double best = std::abs(augmented[static_cast<std::size_t>(col * 8 + col)]);
    for (int row = col + 1; row < 4; ++row) {
      const double candidate = std::abs(augmented[static_cast<std::size_t>(row * 8 + col)]);
      if (candidate > best) {
        best = candidate;
        pivot = row;
      }
    }
    if (best < 1e-12) {
      return false;
    }
    if (pivot != col) {
      for (int k = 0; k < 8; ++k) {
        std::swap(augmented[static_cast<std::size_t>(col * 8 + k)],
                  augmented[static_cast<std::size_t>(pivot * 8 + k)]);
      }
    }
    const double divisor = augmented[static_cast<std::size_t>(col * 8 + col)];
    for (int k = 0; k < 8; ++k) {
      augmented[static_cast<std::size_t>(col * 8 + k)] /= divisor;
    }
    for (int row = 0; row < 4; ++row) {
      if (row == col) {
        continue;
      }
      const double factor = augmented[static_cast<std::size_t>(row * 8 + col)];
      if (factor == 0.0) {
        continue;
      }
      for (int k = 0; k < 8; ++k) {
        augmented[static_cast<std::size_t>(row * 8 + k)] -=
            factor * augmented[static_cast<std::size_t>(col * 8 + k)];
      }
    }
  }
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      inverse[static_cast<std::size_t>(row * 4 + col)] =
          augmented[static_cast<std::size_t>(row * 8 + 4 + col)];
    }
  }
  return true;
}

}  // namespace

KalmanFilter::KalmanFilter(const BoxState& initial, float process_noise_q,
                           float measurement_noise_r)
    : state_(initial), q_(process_noise_q), r_(measurement_noise_r) {
  covariance_.fill(0.0);
  const double r = static_cast<double>(r_);
  at(covariance_, 0, 0) = r;
  at(covariance_, 1, 1) = r;
  at(covariance_, 2, 2) = r;
  at(covariance_, 3, 3) = r;
  at(covariance_, 4, 4) = 10.0;
  at(covariance_, 5, 5) = 10.0;
  at(covariance_, 6, 6) = 10.0;
  at(covariance_, 7, 7) = 10.0;
}

void KalmanFilter::predict(float dt_seconds) {
  const double dt = static_cast<double>(dt_seconds);
  last_dt_ = dt_seconds;
  // F = I with F[i][i+4] = dt for i in 0..3.
  std::array<double, 64> transition{};
  for (int i = 0; i < 8; ++i) {
    at(transition, i, i) = 1.0;
  }
  for (int i = 0; i < 4; ++i) {
    at(transition, i, i + 4) = dt;
  }
  const auto vector = to_vector(state_);
  std::array<double, 8> predicted{};
  for (int row = 0; row < 8; ++row) {
    double sum = 0.0;
    for (int col = 0; col < 8; ++col) {
      sum += at(transition, row, col) * vector[static_cast<std::size_t>(col)];
    }
    predicted[static_cast<std::size_t>(row)] = sum;
  }
  state_ = from_vector(predicted);

  // P = F P F^T + Q
  Covariance fp{};
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 8; ++col) {
      double sum = 0.0;
      for (int k = 0; k < 8; ++k) {
        sum += at(transition, row, k) * at(covariance_, k, col);
      }
      at(fp, row, col) = sum;
    }
  }
  Covariance next{};
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 8; ++col) {
      double sum = 0.0;
      for (int k = 0; k < 8; ++k) {
        sum += at(fp, row, k) * at(transition, col, k);
      }
      at(next, row, col) = sum;
    }
  }
  const double q = static_cast<double>(q_);
  for (int i = 0; i < 4; ++i) {
    at(next, i, i) += q;
  }
  for (int i = 4; i < 8; ++i) {
    at(next, i, i) += 10.0 * q;
  }
  covariance_ = next;
}

void KalmanFilter::update(float cx, float cy, float width, float height) {
  const std::array<double, 4> measurement{cx, cy, width, height};
  const auto vector = to_vector(state_);
  std::array<double, 4> residual{};
  for (int i = 0; i < 4; ++i) {
    residual[static_cast<std::size_t>(i)] = measurement[static_cast<std::size_t>(i)] - vector[static_cast<std::size_t>(i)];
  }
  // S = H P H^T + R  (H selects the first four states)
  std::array<double, 16> s{};
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      s[static_cast<std::size_t>(row * 4 + col)] = at(covariance_, row, col);
    }
  }
  const double r = static_cast<double>(r_);
  for (int i = 0; i < 4; ++i) {
    s[static_cast<std::size_t>(i * 4 + i)] += r;
  }
  std::array<double, 16> s_inverse{};
  if (!invert_4x4(s, s_inverse)) {
    return;
  }
  // K = P H^T S^-1  (8x4)
  std::array<double, 32> gain{};
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 4; ++col) {
      double sum = 0.0;
      for (int k = 0; k < 4; ++k) {
        sum += at(covariance_, row, k) * s_inverse[static_cast<std::size_t>(k * 4 + col)];
      }
      gain[static_cast<std::size_t>(row * 4 + col)] = sum;
    }
  }
  std::array<double, 8> updated = vector;
  for (int row = 0; row < 8; ++row) {
    double sum = 0.0;
    for (int col = 0; col < 4; ++col) {
      sum += gain[static_cast<std::size_t>(row * 4 + col)] * residual[static_cast<std::size_t>(col)];
    }
    updated[static_cast<std::size_t>(row)] += sum;
  }
  state_ = from_vector(updated);

  // P = (I - K H) P
  Covariance next{};
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 8; ++col) {
      double value = at(covariance_, row, col);
      for (int k = 0; k < 4; ++k) {
        value -= gain[static_cast<std::size_t>(row * 4 + k)] * at(covariance_, k, col);
      }
      at(next, row, col) = value;
    }
  }
  covariance_ = next;
}

}  // namespace sentinel::track
