#pragma once

namespace sentinel::rules {

// Score weights (Section 8.8; runtime.scoring can override in later phases).
struct ScoreWeights {
  double w_rule = 0.70;
  double w_base = 0.20;
  double w_conf = 0.10;
};

// Maps a z-score to the baseline sub-score in [0, 1]:
// clamp((z - 1.5) / (z_threshold - 1.5), 0, 1) (Section 6.9 / 8.9).
double baseline_subscore(double z, double z_threshold);

// Fused candidate score (Section 8.8):
//   s_conf    = clamp((mean_confidence - min_confidence) / (1 - min_confidence), 0, 1)
//   s_persist = clamp(observed_hits / (min_hits + 1), 0, 1)
//   score     = clamp(w_rule + w_base * baseline_score
//                     + w_conf * (0.5 * s_conf + 0.5 * s_persist), 0, 1)
double compute_rule_score(double mean_confidence, double min_confidence, double observed_hits,
                          double min_hits, double baseline_score = 0.0,
                          const ScoreWeights& weights = {});

}  // namespace sentinel::rules
