#include "baseline/baseline_service.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <exception>
#include <iterator>
#include <limits>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

#include "baseline/baseline_math.hpp"
#include "core/logging.hpp"
#include "core/time.hpp"

namespace sentinel::baseline {
namespace {

using nlohmann::json;

constexpr std::int64_t kDayMs = 86'400'000;
constexpr int kHoursPerWeek = 7 * 24;
constexpr std::int64_t kWindowRetentionMs = 7 * kDayMs;

struct LocalClock {
  int dow = 0;  // 0=Mon .. 6=Sun
  int hour = 0;
  std::string date;  // YYYY-MM-DD
};

std::optional<LocalClock> local_clock(std::int64_t utc_ms, std::string_view timezone) {
  auto local = core::format_local_ms(utc_ms, timezone);
  if (!local && timezone != "UTC") {
    local = core::format_local_ms(utc_ms, "UTC");
  }
  if (!local) {
    return std::nullopt;
  }
  const std::string& text = local.value();
  if (text.size() < 13U) {
    return std::nullopt;
  }
  LocalClock clock;
  clock.date = text.substr(0, 10);
  clock.hour = (text[11] - '0') * 10 + (text[12] - '0');
  const auto parsed = core::parse_utc_ms(clock.date + "T00:00:00.000Z");
  if (!parsed) {
    return std::nullopt;
  }
  const std::int64_t days = parsed.value() / kDayMs;
  clock.dow = static_cast<int>(((days % 7) + 7 + 3) % 7);
  return clock;
}

bool warmup_time_elapsed(std::int64_t elapsed_ms, int warmup_days) {
  return warmup_days <= 0 ||
         elapsed_ms >= static_cast<std::int64_t>(warmup_days) * kDayMs;
}

void log_warn(core::Logger* logger, std::string_view message, const json& fields) {
  if (logger != nullptr) {
    logger->warn("baseline", message, fields);
  }
}

void log_info(core::Logger* logger, std::string_view message, const json& fields) {
  if (logger != nullptr) {
    logger->info("baseline", message, fields);
  }
}

}  // namespace

BaselineService::BaselineService(BaselineServiceOptions options)
    : options_(std::move(options)) {
  if (options_.db != nullptr) {
    repo_ = std::make_unique<BaselineRepo>(*options_.db);
  }
}

BaselineService::~BaselineService() { stop(); }

std::int64_t BaselineService::now_utc_ms() const {
  return options_.now_utc_ms ? options_.now_utc_ms() : core::utc_now_ms();
}

core::Status BaselineService::start() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (started_) {
    return core::Status::success();
  }
  started_ = true;
  stopping_ = false;
  if (options_.background) {
    try {
      thread_ = std::thread([this] { maintenance_loop(); });
    } catch (const std::exception& error) {
      started_ = false;
      return core::Status::error(
          core::ErrorCode::internal_error,
          std::string("cannot start baseline maintenance thread: ") + error.what(), "baseline");
    }
  }
  return core::Status::success();
}

void BaselineService::stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  cv_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
  std::lock_guard<std::mutex> lock(mutex_);
  flush_locked();
  started_ = false;
}

void BaselineService::maintenance_loop() {
  const int flush_ms = std::max(100, options_.flush_interval_ms);
  const int maintenance_ms = std::max(flush_ms, options_.maintenance_interval_ms);
  std::unique_lock<std::mutex> lock(mutex_);
  auto next_maintenance =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(maintenance_ms);
  while (!stopping_) {
    cv_.wait_for(lock, std::chrono::milliseconds(flush_ms), [this] { return stopping_; });
    if (stopping_) {
      break;
    }
    flush_locked();
    const auto now_steady = std::chrono::steady_clock::now();
    if (now_steady >= next_maintenance) {
      next_maintenance = now_steady + std::chrono::milliseconds(maintenance_ms);
      run_maintenance_locked(now_utc_ms());
    }
  }
}

void BaselineService::flush() {
  std::lock_guard<std::mutex> lock(mutex_);
  flush_locked();
}

void BaselineService::flush_locked() {
  if (!repo_) {
    dirty_buckets_.clear();
    dirty_meta_.clear();
    pending_windows_.clear();
    return;
  }
  if (!dirty_buckets_.empty()) {
    std::vector<BaselineStatsRow> rows;
    for (const auto& [key, buckets] : dirty_buckets_) {
      const auto group_it = groups_.find(key);
      if (group_it == groups_.end()) {
        continue;
      }
      for (const auto& bucket : buckets) {
        const auto bucket_it = group_it->second.buckets.find(bucket);
        if (bucket_it != group_it->second.buckets.end()) {
          rows.push_back(bucket_it->second);
        }
      }
    }
    if (rows.empty()) {
      dirty_buckets_.clear();
    } else {
      const core::Status saved = repo_->upsert_stats_batch(rows);
      if (saved) {
        dirty_buckets_.clear();
      } else {
        log_warn(options_.logger, "cannot persist baseline statistics",
                 {{"error_code", std::string(core::to_string(saved.error().code))},
                  {"detail", saved.error().describe()}});
      }
    }
  }
  if (!dirty_meta_.empty()) {
    std::vector<GroupKey> saved_keys;
    for (const GroupKey& key : dirty_meta_) {
      const auto group_it = groups_.find(key);
      if (group_it == groups_.end()) {
        saved_keys.push_back(key);
        continue;
      }
      const core::Status saved = repo_->upsert_meta(group_it->second.meta);
      if (saved) {
        saved_keys.push_back(key);
      } else {
        log_warn(options_.logger, "cannot persist baseline metadata",
                 {{"camera_id", key.camera_id},
                  {"zone_id", key.zone_id},
                  {"class_name", key.class_name},
                  {"detail", saved.error().describe()}});
      }
    }
    for (const GroupKey& key : saved_keys) {
      dirty_meta_.erase(key);
    }
  }
  if (!pending_windows_.empty()) {
    const core::Status saved = repo_->insert_windows(pending_windows_);
    if (saved) {
      pending_windows_.clear();
    } else {
      log_warn(options_.logger, "cannot persist baseline windows",
               {{"pending", pending_windows_.size()},
                {"detail", saved.error().describe()}});
    }
  }
}

const BaselineCameraConfig* BaselineService::find_camera_locked(
    std::string_view camera_id) const {
  const auto it = options_.cameras.find(std::string(camera_id));
  return it != options_.cameras.end() ? &it->second : nullptr;
}

BaselineService::GroupState& BaselineService::ensure_group_locked(const GroupKey& key,
                                                                   std::int64_t first_seen_ms) {
  const auto found = groups_.find(key);
  if (found != groups_.end()) {
    return found->second;
  }
  GroupState group;
  bool meta_found = false;
  if (repo_) {
    const auto meta = repo_->get_meta(key.camera_id, key.zone_id, key.class_name,
                                     key.zone_hash);
    if (!meta) {
      log_warn(options_.logger, "cannot load baseline metadata",
               {{"camera_id", key.camera_id},
                {"zone_id", key.zone_id},
                {"class_name", key.class_name},
                {"detail", meta.error().describe()}});
    } else if (meta.value().has_value()) {
      group.meta = *meta.value();
      meta_found = true;
    }
    if (!meta_found) {
      // New zone_hash for this zone/class: invalidate old geometry/class
      // buckets and the raw windows used for drift (Section 8.9).
      const core::Status dropped = repo_->delete_other_hashes(
          key.camera_id, key.zone_id, key.class_name, key.zone_hash);
      if (!dropped) {
        log_warn(options_.logger, "cannot reset baseline buckets for new zone hash",
                 {{"camera_id", key.camera_id},
                  {"zone_id", key.zone_id},
                  {"class_name", key.class_name},
                  {"detail", dropped.error().describe()}});
      }
    }
    const auto stats = repo_->list_stats(key.camera_id, key.zone_id, key.class_name,
                                         key.zone_hash);
    if (!stats) {
      log_warn(options_.logger, "cannot load baseline statistics",
               {{"camera_id", key.camera_id},
                {"zone_id", key.zone_id},
                {"class_name", key.class_name},
                {"detail", stats.error().describe()}});
    } else {
      for (BaselineStatsRow row : stats.value()) {
        group.buckets[{row.key.dow_local, row.key.hour_local}] = std::move(row);
      }
    }
  }
  if (!meta_found) {
    group.meta.camera_id = key.camera_id;
    group.meta.zone_id = key.zone_id;
    group.meta.class_name = key.class_name;
    group.meta.zone_hash = key.zone_hash;
    group.meta.first_seen_utc =
        core::format_utc_ms(first_seen_ms > 0 ? first_seen_ms : now_utc_ms());
    dirty_meta_.insert(key);
  }
  auto inserted = groups_.emplace(key, std::move(group));
  return inserted.first->second;
}

std::vector<rules::BaselineEvaluation> BaselineService::commit_window_locked(
    const BaselineWindowObservation& observation, std::int64_t now_utc_ms) {
  std::vector<rules::BaselineEvaluation> evaluations;
  if (observation.camera_id.empty() || observation.zone_id.empty() ||
      observation.class_name.empty() || observation.zone_hash.empty()) {
    return evaluations;
  }
  const BaselineCameraConfig* camera = find_camera_locked(observation.camera_id);
  const BaselineConfig config = camera != nullptr ? camera->config : options_.config;
  if (!config.enabled) {
    return evaluations;
  }
  if (camera != nullptr) {
    bool found_zone = false;
    bool zone_enabled = false;
    for (const BaselineZoneConfig& zone : camera->zones) {
      if (zone.zone_id == observation.zone_id && zone.zone_hash == observation.zone_hash) {
        found_zone = true;
        zone_enabled = zone.enabled;
        break;
      }
    }
    if (!found_zone || !zone_enabled) {
      return evaluations;
    }
  }
  const std::string timezone = camera != nullptr ? camera->timezone : options_.site_timezone;
  const std::int64_t window_start_ms =
      observation.window_start_utc_ms > 0 ? observation.window_start_utc_ms : now_utc_ms;
  std::optional<LocalClock> clock = local_clock(window_start_ms, timezone);
  if (!clock) {
    clock = local_clock(window_start_ms, "UTC");
  }
  if (!clock) {
    return evaluations;
  }
  if (camera != nullptr &&
      std::find(camera->holidays.begin(), camera->holidays.end(), clock->date) !=
          camera->holidays.end()) {
    // Site holidays are excluded from baseline updates/scoring by default
    // (Section 6.9); deterministic rules remain active.
    return evaluations;
  }

  const GroupKey group_key{observation.camera_id, observation.zone_id,
                           observation.class_name, observation.zone_hash};
  GroupState& group = ensure_group_locked(group_key, window_start_ms);

  std::int64_t elapsed_ms = -1;
  if (const auto first_seen = core::parse_utc_ms(group.meta.first_seen_utc)) {
    elapsed_ms = window_start_ms - first_seen.value();
  }
  const bool warmup_time_ok = warmup_time_elapsed(elapsed_ms, config.warmup_days);

  const std::pair<int, int> bucket_key{clock->dow, clock->hour};
  BaselineStatsRow row;
  if (const auto existing = group.buckets.find(bucket_key); existing != group.buckets.end()) {
    row = existing->second;
  }
  row.key.camera_id = observation.camera_id;
  row.key.zone_id = observation.zone_id;
  row.key.class_name = observation.class_name;
  row.key.dow_local = clock->dow;
  row.key.hour_local = clock->hour;
  row.key.zone_hash = observation.zone_hash;

  const std::uint64_t old_n = row.n;
  const std::uint64_t new_n = old_n + 1;
  const auto deltas = default_min_absolute_deltas(config);
  const std::array<std::pair<const char*, double>, 3> observed = {{
      {"count", static_cast<double>(observation.object_count)},
      {"dwell", observation.max_dwell_seconds},
      {"speed", observation.mean_speed},
  }};
  double* const means[3] = {&row.count_mean, &row.dwell_mean, &row.speed_mean};
  double* const m2s[3] = {&row.count_m2, &row.dwell_m2, &row.speed_m2};
  for (std::size_t i = 0; i < observed.size(); ++i) {
    const std::string metric = observed[i].first;
    const double value = observed[i].second;
    WelfordStats stats;
    stats.n = old_n;
    stats.mean = *means[i];
    stats.m2 = *m2s[i];
    const auto delta_it = deltas.find(metric);
    const double min_delta = delta_it != deltas.end() ? delta_it->second : 0.0;
    const bool warmed_up =
        warmup_time_ok && old_n >= static_cast<std::uint64_t>(std::max(1, config.min_samples_per_bucket));
    const BaselineScore score =
        score_baseline(value, stats, config, min_delta, warmed_up);
    if (score.anomalous) {
      if (options_.metrics != nullptr) {
        options_.metrics->increment(
            "baseline_anomalies_total",
            core::MetricLabels{{"camera_id", observation.camera_id}, {"metric", metric}}, 1);
      }
    }
    rules::BaselineEvaluation evaluation;
    evaluation.zone_id = observation.zone_id;
    evaluation.class_name = observation.class_name;
    evaluation.metric = metric;
    evaluation.observed = value;
    evaluation.mean = stats.mean;
    evaluation.sigma = score.sigma;
    evaluation.z = score.z;
    evaluation.samples = old_n;
    evaluation.warmed_up = warmed_up;
    evaluation.min_absolute_delta = min_delta;
    evaluation.s_b = score.score;
    evaluation.at_boundary = true;
    evaluations.push_back(std::move(evaluation));

    const double delta = value - *means[i];
    *means[i] += delta / static_cast<double>(new_n);
    *m2s[i] += delta * (value - *means[i]);
  }
  row.n = new_n;
  row.updated_at_utc = core::format_utc_ms(now_utc_ms);
  group.buckets[bucket_key] = row;
  dirty_buckets_[group_key].insert(bucket_key);

  BaselineWindowRow window_row;
  window_row.camera_id = observation.camera_id;
  window_row.zone_id = observation.zone_id;
  window_row.class_name = observation.class_name;
  window_row.window_start_utc = core::format_utc_ms(window_start_ms);
  window_row.object_count = observation.object_count;
  window_row.max_dwell = observation.max_dwell_seconds;
  window_row.mean_speed = observation.mean_speed;
  pending_windows_.push_back(std::move(window_row));

  if (options_.metrics != nullptr) {
    options_.metrics->increment(
        "baseline_windows_total", core::MetricLabels{{"camera_id", observation.camera_id}}, 1);
  }
  return evaluations;
}

std::vector<rules::BaselineEvaluation> BaselineService::commit_window(
    const BaselineWindowObservation& observation, std::int64_t now_utc_ms) {
  return commit_windows({observation}, now_utc_ms);
}

std::vector<rules::BaselineEvaluation> BaselineService::commit_windows(
    const std::vector<BaselineWindowObservation>& observations, std::int64_t now_utc_ms) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<rules::BaselineEvaluation> results;
  for (const BaselineWindowObservation& observation : observations) {
    std::vector<rules::BaselineEvaluation> one =
        commit_window_locked(observation, now_utc_ms);
    results.insert(results.end(), std::make_move_iterator(one.begin()),
                   std::make_move_iterator(one.end()));
  }
  return results;
}

void BaselineService::reconfigure(BaselineConfig config, int retention_days,
                                  std::map<std::string, BaselineCameraConfig> cameras,
                                  std::string site_timezone) {
  std::lock_guard<std::mutex> lock(mutex_);
  flush_locked();
  options_.config = config;
  options_.retention_days = retention_days;
  options_.cameras = std::move(cameras);
  options_.site_timezone = std::move(site_timezone);
  groups_.clear();
  dirty_buckets_.clear();
  dirty_meta_.clear();
  pending_windows_.clear();
}

BaselineCoverageReport BaselineService::coverage() {
  std::lock_guard<std::mutex> lock(mutex_);
  flush_locked();
  const std::int64_t now_ms = now_utc_ms();
  BaselineCoverageReport report;
  report.enabled = options_.config.enabled;
  report.warmup_days = options_.config.warmup_days;
  report.min_samples_per_bucket = options_.config.min_samples_per_bucket;

  std::int64_t total_warmed = 0;
  std::int64_t total_expected = 0;
  for (const auto& [camera_id, camera] : options_.cameras) {
    (void)camera_id;
    for (const BaselineZoneConfig& zone : camera.zones) {
      for (const std::string& class_name : zone.classes) {
        BaselineCoverageEntry entry;
        entry.camera_id = camera.camera_id;
        entry.zone_id = zone.zone_id;
        entry.zone_name = zone.zone_name;
        entry.class_name = class_name;
        entry.zone_hash = zone.zone_hash;
        entry.warmup_days = camera.config.warmup_days;
        entry.min_samples = camera.config.min_samples_per_bucket;
        entry.buckets_expected = kHoursPerWeek;
        if (!camera.config.enabled || !zone.enabled) {
          entry.state = "disabled";
          report.entries.push_back(std::move(entry));
          continue;
        }

        std::optional<BaselineMetaRow> meta;
        std::vector<BaselineStatsRow> stats;
        if (repo_) {
          const auto meta_result = repo_->get_meta(camera.camera_id, zone.zone_id, class_name,
                                                   zone.zone_hash);
          if (meta_result && meta_result.value().has_value()) {
            meta = *meta_result.value();
          }
          const auto stats_result =
              repo_->list_stats(camera.camera_id, zone.zone_id, class_name, zone.zone_hash);
          if (stats_result) {
            stats = stats_result.value();
          }
        } else {
          const GroupKey key{camera.camera_id, zone.zone_id, class_name, zone.zone_hash};
          const auto group_it = groups_.find(key);
          if (group_it != groups_.end()) {
            meta = group_it->second.meta;
            for (const auto& [bucket, row] : group_it->second.buckets) {
              (void)bucket;
              stats.push_back(row);
            }
          }
        }

        std::int64_t elapsed_ms = -1;
        if (meta.has_value()) {
          entry.first_seen_utc = meta->first_seen_utc;
          if (const auto parsed = core::parse_utc_ms(meta->first_seen_utc)) {
            elapsed_ms = now_ms - parsed.value();
          }
        }
        const bool elapsed_ok = meta.has_value() &&
                                warmup_time_elapsed(elapsed_ms, entry.warmup_days);
        int warmed = 0;
        std::uint64_t max_samples = 0;
        std::string last_updated;
        for (const BaselineStatsRow& row : stats) {
          max_samples = std::max(max_samples, row.n);
          if (elapsed_ok && row.n >= static_cast<std::uint64_t>(entry.min_samples)) {
            ++warmed;
          }
          if (row.updated_at_utc > last_updated) {
            last_updated = row.updated_at_utc;
          }
        }
        entry.samples = max_samples;
        entry.buckets = static_cast<int>(stats.size());
        entry.buckets_warmed = warmed;
        entry.coverage =
            static_cast<double>(warmed) / static_cast<double>(kHoursPerWeek);
        if (!last_updated.empty()) {
          entry.last_updated_utc = last_updated;
        }
        total_expected += kHoursPerWeek;
        total_warmed += warmed;
        if (elapsed_ok && warmed > 0) {
          entry.state = "warmed";
          entry.warmup_day = entry.warmup_days;
        } else {
          entry.state = "warming_up";
          if (meta.has_value() && entry.warmup_days > 0 && elapsed_ms > 0) {
            const std::int64_t day = elapsed_ms / kDayMs + 1;
            entry.warmup_day = static_cast<int>(
                std::clamp<std::int64_t>(day, 1, entry.warmup_days));
          } else {
            entry.warmup_day = 0;
          }
        }
        report.entries.push_back(std::move(entry));
      }
    }
  }
  report.coverage = total_expected > 0
                        ? static_cast<double>(total_warmed) /
                              static_cast<double>(total_expected)
                        : 0.0;
  return report;
}

core::Result<BaselineResetCounts> BaselineService::reset(std::string_view scope,
                                                         std::string_view camera_id,
                                                         std::string_view zone_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  flush_locked();
  if (!repo_) {
    return core::Error{core::ErrorCode::db_error, "baseline repository is not configured",
                       "baseline"};
  }
  auto result = repo_->reset(scope, camera_id, zone_id);
  if (!result) {
    return result.error();
  }
  groups_.clear();
  dirty_buckets_.clear();
  dirty_meta_.clear();
  pending_windows_.clear();
  if (options_.metrics != nullptr) {
    options_.metrics->increment("baseline_resets_total", 1);
  }
  return result;
}

void BaselineService::run_maintenance(std::int64_t now_utc_ms) {
  std::lock_guard<std::mutex> lock(mutex_);
  run_maintenance_locked(now_utc_ms);
}

void BaselineService::run_maintenance_locked(std::int64_t now_utc_ms) {
  flush_locked();
  if (!repo_) {
    return;
  }
  const auto windows_cutoff = core::format_utc_ms(now_utc_ms - kWindowRetentionMs);
  const auto pruned_windows = repo_->prune_windows_before(windows_cutoff);
  if (!pruned_windows) {
    log_warn(options_.logger, "cannot prune baseline windows",
             {{"detail", pruned_windows.error().describe()}});
  }
  if (options_.retention_days > 0) {
    const auto stats_cutoff = core::format_utc_ms(
        now_utc_ms - static_cast<std::int64_t>(options_.retention_days) * kDayMs);
    const auto pruned_stats = repo_->prune_stats_before(stats_cutoff);
    if (!pruned_stats) {
      log_warn(options_.logger, "cannot prune baseline statistics",
               {{"detail", pruned_stats.error().describe()}});
    }
  }

  const std::optional<LocalClock> local = local_clock(now_utc_ms, options_.site_timezone);
  if (!local.has_value() || local->hour < 3) {
    return;  // daily EWMA adaptation runs at/after 03:00 local time
  }
  const std::string today = local->date;
  const auto meta_rows = repo_->list_meta();
  if (!meta_rows) {
    log_warn(options_.logger, "cannot list baseline metadata for drift",
             {{"detail", meta_rows.error().describe()}});
    return;
  }
  int adapted_groups = 0;
  const std::string from_text = core::format_utc_ms(now_utc_ms - kWindowRetentionMs);
  const std::string to_text = core::format_utc_ms(now_utc_ms + 1);
  for (const BaselineMetaRow& meta : meta_rows.value()) {
    if (meta.last_drift_date.has_value() && *meta.last_drift_date == today) {
      continue;
    }
    const BaselineCameraConfig* camera = find_camera_locked(meta.camera_id);
    const BaselineConfig config = camera != nullptr ? camera->config : options_.config;
    if (!config.enabled) {
      continue;
    }
    const std::string timezone = camera != nullptr ? camera->timezone : options_.site_timezone;
    const auto stats = repo_->list_stats(meta.camera_id, meta.zone_id, meta.class_name,
                                         meta.zone_hash);
    if (!stats) {
      log_warn(options_.logger, "cannot load baseline statistics for drift",
               {{"camera_id", meta.camera_id},
                {"zone_id", meta.zone_id},
                {"detail", stats.error().describe()}});
      continue;
    }
    const auto windows =
        repo_->list_windows(meta.camera_id, meta.zone_id, meta.class_name, from_text, to_text);
    if (!windows) {
      log_warn(options_.logger, "cannot load baseline windows for drift",
               {{"camera_id", meta.camera_id},
                {"zone_id", meta.zone_id},
                {"detail", windows.error().describe()}});
      continue;
    }
    struct MetricStats {
      WelfordStats count;
      WelfordStats dwell;
      WelfordStats speed;
    };
    std::map<std::pair<int, int>, MetricStats> recent;
    for (const BaselineWindowRow& window : windows.value()) {
      const auto start_ms = core::parse_utc_ms(window.window_start_utc);
      if (!start_ms) {
        continue;
      }
      const auto window_clock = local_clock(start_ms.value(), timezone);
      if (!window_clock) {
        continue;
      }
      MetricStats& bucket = recent[{window_clock->dow, window_clock->hour}];
      bucket.count.update(static_cast<double>(window.object_count));
      bucket.dwell.update(window.max_dwell);
      bucket.speed.update(window.mean_speed);
    }
    std::vector<BaselineStatsRow> updated;
    updated.reserve(stats.value().size());
    for (BaselineStatsRow row : stats.value()) {
      const auto recent_it = recent.find({row.key.dow_local, row.key.hour_local});
      if (recent_it == recent.end()) {
        continue;
      }
      const MetricStats& values = recent_it->second;
      const auto sample_variance = [](const WelfordStats& value) {
        return value.n > 1 ? value.m2 / static_cast<double>(value.n - 1) : 0.0;
      };
      row.count_mean = ewma_mean_update(row.count_mean, values.count.mean, config.ewma_alpha);
      row.count_m2 =
          ewma_m2_update(row.count_m2, sample_variance(values.count), row.n, config.ewma_alpha);
      row.dwell_mean = ewma_mean_update(row.dwell_mean, values.dwell.mean, config.ewma_alpha);
      row.dwell_m2 =
          ewma_m2_update(row.dwell_m2, sample_variance(values.dwell), row.n, config.ewma_alpha);
      row.speed_mean = ewma_mean_update(row.speed_mean, values.speed.mean, config.ewma_alpha);
      row.speed_m2 =
          ewma_m2_update(row.speed_m2, sample_variance(values.speed), row.n, config.ewma_alpha);
      row.updated_at_utc = core::format_utc_ms(now_utc_ms);
      updated.push_back(std::move(row));
    }
    if (!updated.empty()) {
      const core::Status saved = repo_->upsert_stats_batch(updated);
      if (!saved) {
        log_warn(options_.logger, "cannot persist drifted baseline statistics",
                 {{"camera_id", meta.camera_id},
                  {"zone_id", meta.zone_id},
                  {"detail", saved.error().describe()}});
        continue;
      }
    }
    BaselineMetaRow updated_meta = meta;
    updated_meta.last_drift_date = today;
    const core::Status saved = repo_->upsert_meta(updated_meta);
    if (!saved) {
      log_warn(options_.logger, "cannot persist baseline drift date",
               {{"camera_id", meta.camera_id},
                {"zone_id", meta.zone_id},
                {"detail", saved.error().describe()}});
      continue;
    }
    ++adapted_groups;
  }
  if (adapted_groups > 0) {
    if (options_.metrics != nullptr) {
      options_.metrics->increment("baseline_drift_runs_total", adapted_groups);
    }
    log_info(options_.logger, "baseline drift adapted",
             {{"groups", adapted_groups}, {"date", today}});
  }
}

}  // namespace sentinel::baseline
