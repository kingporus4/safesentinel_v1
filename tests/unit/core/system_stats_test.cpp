#include "core/system_stats.hpp"

#include <gtest/gtest.h>

#include <cmath>

TEST(SystemStatsTest, SamplesFiniteNonNegativeValues) {
  const sentinel::core::ProcessStats stats = sentinel::core::sample_process_stats();
  EXPECT_TRUE(std::isfinite(stats.rss_mb));
  EXPECT_GE(stats.rss_mb, 0.0);
  EXPECT_TRUE(std::isfinite(stats.cpu_percent));
  EXPECT_GE(stats.cpu_percent, 0.0);
}
