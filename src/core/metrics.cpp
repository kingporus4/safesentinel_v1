#include "core/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sentinel::core {
namespace {

double nearest_rank_percentile(const std::vector<double>& sorted, double percentile) {
  if (sorted.empty()) {
    return 0.0;
  }
  const double rank = std::ceil(percentile / 100.0 * static_cast<double>(sorted.size()));
  const auto index = static_cast<std::size_t>(
      std::clamp(rank - 1.0, 0.0, static_cast<double>(sorted.size() - 1)));
  return sorted[index];
}

}  // namespace

MetricsRegistry::MetricsRegistry(std::size_t max_samples_per_histogram)
    : max_samples_(max_samples_per_histogram == 0 ? kDefaultMaxSamples : max_samples_per_histogram) {}

std::string MetricsRegistry::series_key(std::string_view name, const MetricLabels& labels) {
  if (labels.empty()) {
    return std::string(name);
  }
  std::string out(name);
  out.push_back('{');
  bool first = true;
  for (const auto& [key, value] : labels) {
    if (!first) {
      out.push_back(',');
    }
    first = false;
    out += key;
    out.push_back('=');
    out += value;
  }
  out.push_back('}');
  return out;
}

void MetricsRegistry::increment(std::string_view name, std::int64_t delta) {
  increment(name, MetricLabels{}, delta);
}

void MetricsRegistry::increment(std::string_view name, const MetricLabels& labels, std::int64_t delta) {
  const std::string key = series_key(name, labels);
  std::lock_guard<std::mutex> lock(mutex_);
  counters_[key] += delta;
}

void MetricsRegistry::set_gauge(std::string_view name, double value) {
  set_gauge(name, MetricLabels{}, value);
}

void MetricsRegistry::set_gauge(std::string_view name, const MetricLabels& labels, double value) {
  if (!std::isfinite(value)) {
    return;
  }
  const std::string key = series_key(name, labels);
  std::lock_guard<std::mutex> lock(mutex_);
  gauges_[key] = value;
}

void MetricsRegistry::observe(std::string_view name, double value) {
  observe(name, MetricLabels{}, value);
}

void MetricsRegistry::observe(std::string_view name, const MetricLabels& labels, double value) {
  if (!std::isfinite(value)) {
    return;
  }
  const std::string key = series_key(name, labels);
  std::lock_guard<std::mutex> lock(mutex_);
  Histogram& histogram = histograms_[key];
  if (histogram.samples.size() < max_samples_) {
    histogram.samples.push_back(value);
  } else {
    histogram.samples[histogram.next] = value;
    histogram.next = (histogram.next + 1) % max_samples_;
  }
  if (histogram.count == 0) {
    histogram.min = value;
    histogram.max = value;
  } else {
    histogram.min = std::min(histogram.min, value);
    histogram.max = std::max(histogram.max, value);
  }
  histogram.count += 1;
  histogram.sum += value;
}

std::int64_t MetricsRegistry::counter(std::string_view name, const MetricLabels& labels) const {
  const std::string key = series_key(name, labels);
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = counters_.find(key);
  return it == counters_.end() ? 0 : it->second;
}

std::optional<double> MetricsRegistry::gauge(std::string_view name,
                                             const MetricLabels& labels) const {
  const std::string key = series_key(name, labels);
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = gauges_.find(key);
  if (it == gauges_.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<MetricsRegistry::HistogramSummary> MetricsRegistry::histogram(
    std::string_view name, const MetricLabels& labels) const {
  const std::string key = series_key(name, labels);
  std::vector<double> samples_copy;
  HistogramSummary summary;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = histograms_.find(key);
    if (it == histograms_.end()) {
      return std::nullopt;
    }
    const Histogram& histogram = it->second;
    samples_copy = histogram.samples;
    summary.count = histogram.count;
    summary.sum = histogram.sum;
    summary.min = histogram.min;
    summary.max = histogram.max;
  }
  std::sort(samples_copy.begin(), samples_copy.end());
  summary.p50 = nearest_rank_percentile(samples_copy, 50.0);
  summary.p95 = nearest_rank_percentile(samples_copy, 95.0);
  summary.p99 = nearest_rank_percentile(samples_copy, 99.0);
  return summary;
}

nlohmann::ordered_json MetricsRegistry::snapshot_json() const {
  nlohmann::ordered_json counters_json = nlohmann::ordered_json::object();
  nlohmann::ordered_json gauges_json = nlohmann::ordered_json::object();
  nlohmann::ordered_json histograms_json = nlohmann::ordered_json::object();

  std::map<std::string, std::int64_t> counters_copy;
  std::map<std::string, double> gauges_copy;
  std::map<std::string, std::vector<double>> sample_copies;
  struct Lifetime {
    std::uint64_t count = 0;
    double sum = 0.0;
    double min = 0.0;
    double max = 0.0;
  };
  std::map<std::string, Lifetime> lifetimes;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    counters_copy = counters_;
    gauges_copy = gauges_;
    for (const auto& [key, histogram] : histograms_) {
      sample_copies[key] = histogram.samples;
      lifetimes[key] = Lifetime{histogram.count, histogram.sum, histogram.min, histogram.max};
    }
  }

  for (const auto& [key, value] : counters_copy) {
    counters_json[key] = value;
  }
  for (const auto& [key, value] : gauges_copy) {
    gauges_json[key] = value;
  }
  for (auto& [key, samples] : sample_copies) {
    const Lifetime& lifetime = lifetimes[key];
    std::sort(samples.begin(), samples.end());
    nlohmann::ordered_json entry = nlohmann::ordered_json::object();
    entry["count"] = lifetime.count;
    entry["sum"] = lifetime.sum;
    entry["min"] = lifetime.min;
    entry["max"] = lifetime.max;
    entry["p50"] = nearest_rank_percentile(samples, 50.0);
    entry["p95"] = nearest_rank_percentile(samples, 95.0);
    entry["p99"] = nearest_rank_percentile(samples, 99.0);
    histograms_json[key] = std::move(entry);
  }

  nlohmann::ordered_json root = nlohmann::ordered_json::object();
  root["counters"] = std::move(counters_json);
  root["gauges"] = std::move(gauges_json);
  root["histograms"] = std::move(histograms_json);
  return root;
}

void MetricsRegistry::reset() {
  std::lock_guard<std::mutex> lock(mutex_);
  counters_.clear();
  gauges_.clear();
  histograms_.clear();
}

}  // namespace sentinel::core
