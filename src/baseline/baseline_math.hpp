#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "baseline/baseline_config.hpp"

namespace sentinel::baseline {

// Numerical accumulator for one metric of one bucket (Section 8.9).
struct WelfordStats {
  double mean = 0.0;
  double m2 = 0.0;
  std::uint64_t n = 0;

  void update(double value) noexcept;
  [[nodiscard]] double sigma() const noexcept;
};

struct BaselineScore {
  double z = 0.0;
  double sigma = 0.0;  // effective sigma after applying the robust floor
  double delta = 0.0;
  double score = 0.0;  // s_b in [0,1]
  bool delta_ok = false;
  bool anomalous = false;
};

// Robust effective sigma: max(sqrt(m2/(n-1)), max(floor_min, floor_ratio*mean)).
double effective_sigma(const WelfordStats& stats, const BaselineConfig& config) noexcept;

// Scores an observed window value against the bucket's previous statistics.
// `score` is 0 and `anomalous` is false while the bucket is warming up.
BaselineScore score_baseline(double observed, const WelfordStats& stats,
                             const BaselineConfig& config, double min_absolute_delta,
                             bool warmed_up) noexcept;

// Metric-specific minimum deltas (Section 8.9): count max(1, 0.5*floor_min),
// dwell 15 s, speed 0.01 normalized units.
std::map<std::string, double> default_min_absolute_deltas(const BaselineConfig& config);

// Daily EWMA drift adaptation (Section 8.9): mean = (1-alpha)*mean +
// alpha*recent_mean; m2 moves toward recent variance by EWMA alpha but is
// bounded to +/-20% of its previous value per adaptation.
double ewma_mean_update(double previous_mean, double recent_mean, double alpha) noexcept;
double ewma_m2_update(double previous_m2, double recent_variance, std::uint64_t n,
                      double alpha) noexcept;

}  // namespace sentinel::baseline
