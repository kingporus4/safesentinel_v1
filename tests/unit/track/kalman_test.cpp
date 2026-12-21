#include "track/kalman.hpp"

#include <gtest/gtest.h>

#include <cmath>

using sentinel::track::BoxState;
using sentinel::track::KalmanFilter;

TEST(KalmanTest, PredictWithZeroVelocityKeepsPosition) {
  BoxState initial;
  initial.cx = 0.5F;
  initial.cy = 0.5F;
  initial.w = 0.2F;
  initial.h = 0.4F;
  KalmanFilter filter(initial);
  filter.predict(0.5F);
  EXPECT_NEAR(filter.state().cx, 0.5F, 1e-5F);
  EXPECT_NEAR(filter.state().cy, 0.5F, 1e-5F);
  EXPECT_NEAR(filter.state().w, 0.2F, 1e-5F);
  EXPECT_NEAR(filter.state().h, 0.4F, 1e-5F);
  EXPECT_FLOAT_EQ(filter.last_dt_seconds(), 0.5F);

  filter.predict(0.0F);
  EXPECT_NEAR(filter.state().cx, 0.5F, 1e-5F);
}

TEST(KalmanTest, UpdateMovesStateTowardMeasurement) {
  BoxState initial{0.2F, 0.3F, 0.1F, 0.2F, 0.0F, 0.0F, 0.0F, 0.0F};
  KalmanFilter filter(initial);
  filter.update(0.22F, 0.30F, 0.1F, 0.2F);
  EXPECT_GT(filter.state().cx, 0.2F);
  EXPECT_LE(filter.state().cx, 0.22F);
  EXPECT_NEAR(filter.state().cy, 0.3F, 1e-4F);

  // After a prediction step the position/velocity covariance couples, so the
  // next shifted measurement also changes the velocity estimate.
  KalmanFilter moving(initial);
  moving.predict(1.0F / 3.0F);
  moving.update(0.23F, 0.30F, 0.1F, 0.2F);
  EXPECT_GT(moving.state().vcx, 0.0F);
  EXPECT_GT(moving.state().cx, 0.215F);
}

TEST(KalmanTest, ConvergesToConstantVelocityTrajectory) {
  const float dt = 1.0F / 3.0F;
  const float start_x = 0.1F;
  const float start_y = 0.2F;
  const float vx = 0.1F;
  const float vy = 0.05F;
  BoxState initial{start_x, start_y, 0.1F, 0.2F, 0.0F, 0.0F, 0.0F, 0.0F};
  KalmanFilter filter(initial);
  float truth_x = start_x;
  float truth_y = start_y;
  for (int step = 0; step < 24; ++step) {
    truth_x += vx * dt;
    truth_y += vy * dt;
    filter.predict(dt);
    filter.update(truth_x, truth_y, 0.1F, 0.2F);
  }
  const BoxState& state = filter.state();
  EXPECT_NEAR(state.cx, truth_x, 0.01F);
  EXPECT_NEAR(state.cy, truth_y, 0.01F);
  EXPECT_NEAR(state.vcx, vx, 0.02F);
  EXPECT_NEAR(state.vcy, vy, 0.02F);
  EXPECT_NEAR(state.w, 0.1F, 0.01F);
  EXPECT_NEAR(state.h, 0.2F, 0.01F);
  EXPECT_NEAR(state.vw, 0.0F, 0.02F);

  // Predict-only extrapolates the learned velocity.
  KalmanFilter forward = filter;
  forward.predict(1.0F);
  EXPECT_NEAR(forward.state().cx, state.cx + state.vcx, 1e-3F);
  EXPECT_NEAR(forward.state().cy, state.cy + state.vcy, 1e-3F);
  EXPECT_NEAR(forward.state().vcx, state.vcx, 1e-4F);
}

TEST(KalmanTest, TracksSizeVelocity) {
  const float dt = 1.0F / 3.0F;
  const float vw = 0.03F;
  BoxState initial{0.5F, 0.5F, 0.1F, 0.2F, 0.0F, 0.0F, 0.0F, 0.0F};
  KalmanFilter filter(initial);
  float truth_w = 0.1F;
  for (int step = 0; step < 24; ++step) {
    truth_w += vw * dt;
    filter.predict(dt);
    filter.update(0.5F, 0.5F, truth_w, 0.2F);
  }
  EXPECT_NEAR(filter.state().w, truth_w, 0.01F);
  EXPECT_NEAR(filter.state().vw, vw, 0.02F);
  EXPECT_NEAR(filter.state().cx, 0.5F, 0.01F);
}
