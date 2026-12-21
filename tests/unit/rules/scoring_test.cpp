#include "rules/scoring.hpp"

#include <gtest/gtest.h>

using sentinel::rules::baseline_subscore;
using sentinel::rules::compute_rule_score;
using sentinel::rules::ScoreWeights;

TEST(ScoringTest, BaselineSubscoreMapping) {
  EXPECT_DOUBLE_EQ(baseline_subscore(1.5, 3.5), 0.0);
  EXPECT_DOUBLE_EQ(baseline_subscore(3.5, 3.5), 1.0);
  EXPECT_DOUBLE_EQ(baseline_subscore(2.5, 3.5), 0.5);
  EXPECT_DOUBLE_EQ(baseline_subscore(5.0, 3.5), 1.0);
  EXPECT_DOUBLE_EQ(baseline_subscore(-1.0, 3.5), 0.0);
  // Degenerate threshold (<= 1.5) behaves as a step.
  EXPECT_DOUBLE_EQ(baseline_subscore(2.0, 1.5), 1.0);
  EXPECT_DOUBLE_EQ(baseline_subscore(1.0, 1.5), 0.0);
}

TEST(ScoringTest, FusedRuleScoreFormula) {
  // conf=1, min_conf=0 -> s_conf = 1; hits=3, min_hits=3 -> s_persist = 0.75.
  // score = 0.70 + 0.20*0 + 0.10*(0.5*1 + 0.5*0.75) = 0.7875
  EXPECT_NEAR(compute_rule_score(1.0, 0.0, 3.0, 3.0), 0.7875, 1e-9);
  EXPECT_NEAR(compute_rule_score(1.0, 0.0, 3.0, 3.0, 1.0), 0.9875, 1e-9);
  // mean confidence equal to the minimum -> s_conf = 0.
  // score = 0.70 + 0.10*(0.5*0 + 0.5*0.75) = 0.7375
  EXPECT_NEAR(compute_rule_score(0.35, 0.35, 3.0, 3.0), 0.7375, 1e-9);
  // No hits: s_persist = 0.
  EXPECT_NEAR(compute_rule_score(1.0, 0.0, 0.0, 3.0), 0.75, 1e-9);
  // min_confidence >= 1 degenerates to a threshold.
  EXPECT_NEAR(compute_rule_score(1.0, 1.0, 3.0, 3.0), 0.7875, 1e-9);
  EXPECT_NEAR(compute_rule_score(0.99, 1.0, 3.0, 3.0), 0.7375, 1e-9);
  // clamp above 1 and boundary values.
  EXPECT_NEAR(compute_rule_score(2.0, 0.0, 100.0, 1.0, 5.0), 1.0, 1e-9);
  EXPECT_NEAR(compute_rule_score(1.0, 0.0, 100.0, 1.0, 0.0), 0.8, 1e-9);
  EXPECT_NEAR(compute_rule_score(0.0, 0.0, 0.0, 0.0), 0.70, 1e-9);
  EXPECT_GE(compute_rule_score(0.5, 0.0, 1.0, 1.0), 0.70);
  EXPECT_LE(compute_rule_score(0.5, 0.0, 1.0, 1.0), 1.0);
}

TEST(ScoringTest, CustomWeightsAreRespected) {
  ScoreWeights weights;
  weights.w_rule = 0.5;
  weights.w_base = 0.3;
  weights.w_conf = 0.2;
  EXPECT_NEAR(compute_rule_score(1.0, 0.0, 3.0, 3.0, 1.0, weights),
              0.5 + 0.3 + 0.2 * (0.5 + 0.375), 1e-9);
}
