#include "baseline/baseline_math.hpp"

#include <algorithm>
#include <cmath>

namespace sentinel::baseline {
namespace {

double clamp01(double value) noexcept {
  if (!std::isfinite(value)) {
    return 0.0;
  }
  return std::clamp(value, 0.0, 1.0);
}

}  // namespace

void WelfordStats::update(double value) noexcept {
  ++n;
  const double delta = value - mean;
  mean += delta / static_cast<double>(n);
  m2 += delta * (value - mean);
}

double WelfordStats::sigma() const noexcept {
  if (n < 2 || m2 <= 0.0) {
    return 0.0;
  }
  return std::sqrt(m2 / static_cast<double>(n - 1));
}

double effective_sigma(const WelfordStats& stats, const BaselineConfig& config) noexcept {
  const double robust_floor =
      std::max(config.sigma_floor_min, config.sigma_floor_ratio * std::max(stats.mean, 0.0));
  return std::max(stats.sigma(), robust_floor);
}

BaselineScore score_baseline(double observed, const WelfordStats& stats,
                             const BaselineConfig& config, double min_absolute_delta,
                             bool warmed_up) noexcept {
  BaselineScore result;
  result.delta = observed - stats.mean;
  result.sigma = effective_sigma(stats, config);
  if (result.sigma > 0.0) {
    result.z = result.delta / result.sigma;
  }
  result.delta_ok = result.delta + 1e-12 >= min_absolute_delta;
  const double span = config.z_threshold - 1.5;
  const double raw_score =
      span > 1e-9 ? (result.z - 1.5) / span : (result.z >= config.z_threshold ? 1.0 : 0.0);
  result.score = warmed_up ? clamp01(raw_score) : 0.0;
  result.anomalous = warmed_up && result.z + 1e-9 >= config.z_threshold && result.delta_ok;
  return result;
}

std::map<std::string, double> default_min_absolute_deltas(const BaselineConfig& config) {
  std::map<std::string, double> deltas;
  deltas["count"] = std::max(1.0, 0.5 * config.sigma_floor_min);
  deltas["dwell"] = 15.0;
  deltas["speed"] = 0.01;
  return deltas;
}

double ewma_mean_update(double previous_mean, double recent_mean, double alpha) noexcept {
  const double clamped_alpha = std::clamp(alpha, 0.0, 1.0);
  return (1.0 - clamped_alpha) * previous_mean + clamped_alpha * recent_mean;
}

double ewma_m2_update(double previous_m2, double recent_variance, std::uint64_t n,
                      double alpha) noexcept {
  const double count = n > 1 ? static_cast<double>(n - 1) : 1.0;
  const double target = std::max(0.0, recent_variance) * count;
  if (previous_m2 <= 0.0) {
    return target;
  }
  const double clamped_alpha = std::clamp(alpha, 0.0, 1.0);
  double proposed = previous_m2 + clamped_alpha * (target - previous_m2);
  const double max_delta = 0.2 * previous_m2;
  proposed = std::clamp(proposed, previous_m2 - max_delta, previous_m2 + max_delta);
  return std::max(0.0, proposed);
}

}  // namespace sentinel::baseline
