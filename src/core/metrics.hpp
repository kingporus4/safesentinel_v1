#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

namespace sentinel::core {

using MetricLabels = std::map<std::string, std::string>;

// Thread-safe registry for the observability metrics in Section 6.16.
// Histograms keep the most recent `max_samples_per_histogram` observations per
// series (bounded memory) and report exact nearest-rank percentiles over that
// window; count/sum/min/max cover the full lifetime of the series.
class MetricsRegistry {
 public:
  static constexpr std::size_t kDefaultMaxSamples = 4096;

  struct HistogramSummary {
    std::uint64_t count = 0;
    double sum = 0.0;
    double min = 0.0;
    double max = 0.0;
    double p50 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
  };

  explicit MetricsRegistry(std::size_t max_samples_per_histogram = kDefaultMaxSamples);

  void increment(std::string_view name, std::int64_t delta = 1);
  void increment(std::string_view name, const MetricLabels& labels, std::int64_t delta = 1);

  void set_gauge(std::string_view name, double value);
  void set_gauge(std::string_view name, const MetricLabels& labels, double value);

  void observe(std::string_view name, double value);
  void observe(std::string_view name, const MetricLabels& labels, double value);

  // Returns 0 when the counter does not exist.
  [[nodiscard]] std::int64_t counter(std::string_view name, const MetricLabels& labels = {}) const;
  [[nodiscard]] std::optional<double> gauge(std::string_view name,
                                            const MetricLabels& labels = {}) const;
  [[nodiscard]] std::optional<HistogramSummary> histogram(
      std::string_view name, const MetricLabels& labels = {}) const;

  [[nodiscard]] nlohmann::ordered_json snapshot_json() const;
  void reset();

  static std::string series_key(std::string_view name, const MetricLabels& labels);

 private:
  struct Histogram {
    std::vector<double> samples;
    std::size_t next = 0;
    std::uint64_t count = 0;
    double sum = 0.0;
    double min = 0.0;
    double max = 0.0;
  };

  mutable std::mutex mutex_;
  std::size_t max_samples_;
  std::map<std::string, std::int64_t> counters_;
  std::map<std::string, double> gauges_;
  std::map<std::string, Histogram> histograms_;
};

}  // namespace sentinel::core
