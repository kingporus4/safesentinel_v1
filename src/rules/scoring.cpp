#include "rules/scoring.hpp"

#include <algorithm>
#include <cmath>

namespace sentinel::rules {
namespace {

double clamp01(double value) {
  if (!std::isfinite(value)) {
    return 0.0;
  }
  return std::clamp(value, 0.0, 1.0);
}

}  // namespace

double baseline_subscore(double z, double z_threshold) {
  if (!std::isfinite(z) || !std::isfinite(z_threshold)) {
    return 0.0;
  }
  const double span = z_threshold - 1.5;
  if (span <= 1e-9) {
    return z >= z_threshold ? 1.0 : 0.0;
  }
  return clamp01((z - 1.5) / span);
}

double compute_rule_score(double mean_confidence, double min_confidence, double observed_hits,
                          double min_hits, double baseline_score, const ScoreWeights& weights) {
  double confidence_score = 0.0;
  if (min_confidence >= 1.0) {
    confidence_score = mean_confidence >= 1.0 ? 1.0 : 0.0;
  } else {
    confidence_score = clamp01((mean_confidence - min_confidence) / (1.0 - min_confidence));
  }
  double persist_score = 0.0;
  if (min_hits >= 0.0) {
    persist_score = clamp01(observed_hits / (min_hits + 1.0));
  }
  return clamp01(weights.w_rule + weights.w_base * clamp01(baseline_score) +
                 weights.w_conf * (0.5 * confidence_score + 0.5 * persist_score));
}

}  // namespace sentinel::rules
