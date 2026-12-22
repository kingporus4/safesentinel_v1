#include "baseline/baseline_math.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using sentinel::baseline::BaselineConfig;
using sentinel::baseline::BaselineScore;
using sentinel::baseline::WelfordStats;
using sentinel::baseline::default_min_absolute_deltas;
using sentinel::baseline::effective_sigma;
using sentinel::baseline::ewma_m2_update;
using sentinel::baseline::ewma_mean_update;
using sentinel::baseline::score_baseline;

TEST(BaselineMathTest, WelfordMatchesNaiveMeanAndVariance) {
  const std::vector<double> values{2.0, 4.0, 4.0, 4.0, 5.0, 5.0, 7.0, 9.0};
  WelfordStats stats;
  double sum = 0.0;
  for (const double value : values) {
    stats.update(value);
    sum += value;
  }
  const double naive_mean = sum / static_cast<double>(values.size());
  double squared = 0.0;
  for (const double value : values) {
    squared += (value - naive_mean) * (value - naive_mean);
  }
  EXPECT_EQ(stats.n, values.size());
  EXPECT_NEAR(stats.mean, 5.0, 1e-12);
  EXPECT_NEAR(stats.mean, naive_mean, 1e-12);
  EXPECT_NEAR(stats.m2, 32.0, 1e-12);
  EXPECT_NEAR(stats.m2, squared, 1e-12);
  EXPECT_NEAR(stats.sigma(), std::sqrt(32.0 / 7.0), 1e-12);
}

TEST(BaselineMathTest, SingleSampleAndZeroVarianceUseSigmaFloor) {
  WelfordStats stats;
  stats.update(4.0);
  EXPECT_EQ(stats.n, 1U);
  EXPECT_DOUBLE_EQ(stats.m2, 0.0);
  EXPECT_DOUBLE_EQ(stats.sigma(), 0.0);

  BaselineConfig config;
  config.sigma_floor_min = 0.5;
  config.sigma_floor_ratio = 0.1;
  // 0.1 * 4 = 0.4 < 0.5 -> floor is 0.5.
  EXPECT_DOUBLE_EQ(effective_sigma(stats, config), 0.5);
  stats.update(4.0);
  EXPECT_DOUBLE_EQ(stats.sigma(), 0.0);
  EXPECT_DOUBLE_EQ(effective_sigma(stats, config), 0.5);

  // Large mean raises the ratio floor above the minimum.
  WelfordStats large;
  large.update(100.0);
  large.update(100.0);
  large.mean = 100.0;
  EXPECT_DOUBLE_EQ(effective_sigma(large, config), 10.0);
}

TEST(BaselineMathTest, WarmUpGatesScoringAndAnomalies) {
  WelfordStats stats;
  for (int i = 0; i < 10; ++i) {
    stats.update(static_cast<double>(i % 2));
  }
  BaselineConfig config;
  const double delta = default_min_absolute_deltas(config).at("count");

  const BaselineScore cold = score_baseline(50.0, stats, config, delta, false);
  EXPECT_FALSE(cold.anomalous);
  EXPECT_DOUBLE_EQ(cold.score, 0.0);
  EXPECT_TRUE(cold.delta_ok);
  EXPECT_GT(cold.z, config.z_threshold);

  const BaselineScore warm = score_baseline(50.0, stats, config, delta, true);
  EXPECT_TRUE(warm.anomalous);
  EXPECT_DOUBLE_EQ(warm.score, 1.0);
}

TEST(BaselineMathTest, SpikeDetectionAndZeroToOneSuppression) {
  BaselineConfig config;
  const auto deltas = default_min_absolute_deltas(config);
  EXPECT_DOUBLE_EQ(deltas.at("count"), 1.0);
  EXPECT_DOUBLE_EQ(deltas.at("dwell"), 15.0);
  EXPECT_DOUBLE_EQ(deltas.at("speed"), 0.01);

  WelfordStats quiet;
  for (int i = 0; i < 12; ++i) {
    quiet.update(0.0);
  }
  // 0 -> 1: z = 2.0 below 3.5 threshold -> suppressed.
  const BaselineScore one = score_baseline(1.0, quiet, config, deltas.at("count"), true);
  EXPECT_TRUE(one.delta_ok);
  EXPECT_NEAR(one.z, 2.0, 1e-9);
  EXPECT_FALSE(one.anomalous);
  // 0 -> 2: z = 4.0 and delta passes -> anomalous.
  const BaselineScore two = score_baseline(2.0, quiet, config, deltas.at("count"), true);
  EXPECT_TRUE(two.anomalous);
  EXPECT_GE(two.score, 0.9);
  EXPECT_LE(two.score, 1.0);

  WelfordStats spike;
  for (int i = 0; i < 20; ++i) {
    spike.update(5.0);
  }
  const BaselineScore fired = score_baseline(15.0, spike, config, deltas.at("count"), true);
  EXPECT_TRUE(fired.anomalous);
  EXPECT_NEAR(fired.delta, 10.0, 1e-12);
  EXPECT_NEAR(fired.z, 20.0, 1e-9);
  EXPECT_DOUBLE_EQ(fired.score, 1.0);
}

TEST(BaselineMathTest, DeltaGuardRejectsLargeZWithSmallAbsoluteChange) {
  BaselineConfig config;
  config.sigma_floor_min = 0.001;
  config.sigma_floor_ratio = 0.0;
  WelfordStats stats;
  for (int i = 0; i < 20; ++i) {
    stats.update(i % 2 == 0 ? 1.0 : 1.02);
  }
  // Tiny variance -> huge z, but delta 0.2 is below the dwell floor of 15 s.
  const BaselineScore score = score_baseline(1.2, stats, config, 15.0, true);
  EXPECT_FALSE(score.delta_ok);
  EXPECT_GT(score.z, config.z_threshold);
  EXPECT_FALSE(score.anomalous);
  EXPECT_GE(score.score, 0.9);  // z mapping is reported, but delta guard blocks firing
}

TEST(BaselineMathTest, MetricDeltaDefaultsRespectSigmaFloor) {
  BaselineConfig config;
  config.sigma_floor_min = 4.0;
  const auto deltas = default_min_absolute_deltas(config);
  EXPECT_DOUBLE_EQ(deltas.at("count"), 2.0);
  EXPECT_DOUBLE_EQ(deltas.at("dwell"), 15.0);
  EXPECT_DOUBLE_EQ(deltas.at("speed"), 0.01);
}

TEST(BaselineMathTest, EwmaDriftAdaptationBoundsAndDirection) {
  EXPECT_DOUBLE_EQ(ewma_mean_update(10.0, 20.0, 0.05), 10.5);
  EXPECT_DOUBLE_EQ(ewma_mean_update(10.0, 20.0, 0.0), 10.0);
  EXPECT_DOUBLE_EQ(ewma_mean_update(10.0, 20.0, 1.0), 20.0);

  // Moves toward a recent variance of 10 (target m2 = 10 for n=2): 100 -> 95.5.
  const double down = ewma_m2_update(100.0, 10.0, 2, 0.05);
  EXPECT_LT(down, 100.0);
  EXPECT_NEAR(down, 95.5, 1e-9);

  // Large target variance is clamped to +20% per adaptation.
  const double up = ewma_m2_update(100.0, 10000.0, 2, 0.05);
  EXPECT_GT(up, 100.0);
  EXPECT_NEAR(up, 120.0, 1e-9);

  // A target of zero is clamped to -20% per adaptation.
  const double zeroed = ewma_m2_update(100.0, 0.0, 2, 1.0);
  EXPECT_NEAR(zeroed, 80.0, 1e-9);

  // Zero previous m2 adopts the recent target directly (cannot decrease from 0).
  EXPECT_NEAR(ewma_m2_update(0.0, 4.0, 5, 0.05), 16.0, 1e-9);
}

}  // namespace
