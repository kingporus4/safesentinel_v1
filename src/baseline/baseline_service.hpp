#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "baseline/baseline_aggregator.hpp"
#include "baseline/baseline_config.hpp"
#include "baseline/baseline_repo.hpp"
#include "core/metrics.hpp"
#include "core/result.hpp"
#include "rules/rule_context.hpp"
#include "store/sqlite.hpp"

namespace sentinel::core {
class Logger;
}

namespace sentinel::baseline {

struct BaselineServiceOptions {
  std::string site_timezone = "UTC";
  BaselineConfig config;
  std::map<std::string, BaselineCameraConfig> cameras;
  store::Database* db = nullptr;
  core::MetricsRegistry* metrics = nullptr;
  core::Logger* logger = nullptr;
  bool background = true;
  int flush_interval_ms = 2000;
  int maintenance_interval_ms = 60000;
  int retention_days = 400;
  std::function<std::int64_t()> now_utc_ms;
};

struct BaselineCoverageEntry {
  std::string camera_id;
  std::string zone_id;
  std::string zone_name;
  std::string class_name;
  std::string zone_hash;
  std::string state;  // warmed | warming_up | disabled
  int warmup_day = 0;
  int warmup_days = 7;
  std::uint64_t samples = 0;
  int min_samples = 12;
  int buckets_expected = 168;
  int buckets = 0;
  int buckets_warmed = 0;
  double coverage = 0.0;  // [0,1] across the 168 hour-of-week buckets
  std::optional<std::string> first_seen_utc;
  std::optional<std::string> last_updated_utc;
};

struct BaselineCoverageReport {
  bool enabled = true;
  int warmup_days = 7;
  int min_samples_per_bucket = 12;
  double coverage = 0.0;  // [0,1] across all enabled zone/class groups
  std::vector<BaselineCoverageEntry> entries;
};

// Statistical baseline layer (Sections 6.9 / 8.9):
//  - folds finalized tumbling-window observations into per-bucket Welford
//    statistics (camera, zone, class, local dow, hour, zone_hash),
//  - scores each window against the previous statistics before folding it
//    (cold-start safe: no anomalies while warming up),
//  - batches writes through a background maintenance thread,
//  - runs daily EWMA drift adaptation and raw-window retention pruning,
//  - exposes coverage/warm-up reporting and reset for the API.
//
// Thread-safe: camera threads call commit_windows(), the maintenance thread
// flushes/adapts, and API threads call coverage()/reset().
class BaselineService {
 public:
  explicit BaselineService(BaselineServiceOptions options);
  ~BaselineService();

  BaselineService(const BaselineService&) = delete;
  BaselineService& operator=(const BaselineService&) = delete;

  core::Status start();
  void stop();

  // Persists queued statistics, metadata and raw window rows.
  void flush();

  // Scores and folds finalized window observations. Returns boundary
  // evaluations (three metrics per observation) for the rule engine.
  std::vector<rules::BaselineEvaluation> commit_window(
      const BaselineWindowObservation& observation, std::int64_t now_utc_ms);
  std::vector<rules::BaselineEvaluation> commit_windows(
      const std::vector<BaselineWindowObservation>& observations,
      std::int64_t now_utc_ms);

  // Hot reload: replaces the global baseline config, retention window and
  // per-camera profiles (zone geometry/class changes produce new zone hashes
  // and cold-start affected buckets).
  void reconfigure(BaselineConfig config, int retention_days,
                   std::map<std::string, BaselineCameraConfig> cameras,
                   std::string site_timezone);

  BaselineCoverageReport coverage();
  core::Result<BaselineResetCounts> reset(std::string_view scope,
                                          std::string_view camera_id = {},
                                          std::string_view zone_id = {});

  // Runs retention pruning and daily EWMA drift adaptation at `now_utc_ms`.
  void run_maintenance(std::int64_t now_utc_ms);

  [[nodiscard]] std::int64_t now_utc_ms() const;

 private:
  struct GroupKey {
    std::string camera_id;
    std::string zone_id;
    std::string class_name;
    std::string zone_hash;

    friend bool operator<(const GroupKey& a, const GroupKey& b) {
      return std::tie(a.camera_id, a.zone_id, a.class_name, a.zone_hash) <
             std::tie(b.camera_id, b.zone_id, b.class_name, b.zone_hash);
    }
  };
  struct GroupState {
    BaselineMetaRow meta;
    std::map<std::pair<int, int>, BaselineStatsRow> buckets;
  };

  void maintenance_loop();
  void run_maintenance_locked(std::int64_t now_utc_ms);
  void flush_locked();
  GroupState& ensure_group_locked(const GroupKey& key, std::int64_t first_seen_ms);
  std::vector<rules::BaselineEvaluation> commit_window_locked(
      const BaselineWindowObservation& observation, std::int64_t now_utc_ms);
  const BaselineCameraConfig* find_camera_locked(std::string_view camera_id) const;

  BaselineServiceOptions options_;
  std::unique_ptr<BaselineRepo> repo_;
  mutable std::mutex mutex_;
  std::map<GroupKey, GroupState> groups_;
  std::map<GroupKey, std::set<std::pair<int, int>>> dirty_buckets_;
  std::set<GroupKey> dirty_meta_;
  std::vector<BaselineWindowRow> pending_windows_;
  std::condition_variable cv_;
  std::thread thread_;
  bool started_ = false;
  bool stopping_ = false;
};

}  // namespace sentinel::baseline
