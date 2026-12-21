#pragma once

#include <array>

namespace sentinel::track {

// Kalman state on normalized box [cx, cy, w, h] with velocity [vcx, vcy, vw, vh]
// in normalized units per second (Section 8.4).
struct BoxState {
  float cx = 0.0F;
  float cy = 0.0F;
  float w = 0.0F;
  float h = 0.0F;
  float vcx = 0.0F;
  float vcy = 0.0F;
  float vw = 0.0F;
  float vh = 0.0F;
};

// 8-state constant-velocity Kalman filter. Transition uses the supplied dt;
// process noise is diag[1,1,1,1,10,10,10,10] * q and measurement noise is
// diag[1,1,1,1] * r (Section 8.4 defaults q=0.01, r=0.1).
class KalmanFilter {
 public:
  static constexpr int kStateSize = 8;
  static constexpr int kMeasureSize = 4;

  explicit KalmanFilter(const BoxState& initial, float process_noise_q = 0.01F,
                        float measurement_noise_r = 0.1F);

  void predict(float dt_seconds);
  void update(float cx, float cy, float width, float height);

  [[nodiscard]] const BoxState& state() const noexcept { return state_; }
  [[nodiscard]] float last_dt_seconds() const noexcept { return last_dt_; }

 private:
  BoxState state_;
  std::array<double, kStateSize * kStateSize> covariance_{};
  float q_ = 0.01F;
  float r_ = 0.1F;
  float last_dt_ = 0.0F;
};

}  // namespace sentinel::track
