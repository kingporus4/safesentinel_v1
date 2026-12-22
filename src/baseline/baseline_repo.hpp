#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::baseline {

// Key of one hourly bucket in stats_hourly (Section 7.4).
struct BaselineBucketKey {
  std::string camera_id;
  std::string zone_id;
  std::string class_name;
  int dow_local = 0;    // 0=Mon .. 6=Sun
  int hour_local = 0;   // 0..23
  std::string zone_hash;
};

struct BaselineStatsRow {
  BaselineBucketKey key;
  std::uint64_t n = 0;
  double count_mean = 0.0;
  double count_m2 = 0.0;
  double dwell_mean = 0.0;
  double dwell_m2 = 0.0;
  double speed_mean = 0.0;
  double speed_m2 = 0.0;
  std::string updated_at_utc;
};

// Raw tumbling-window observation persisted in baseline_windows for drift
// computation and reporting. `window_start_utc` is an ISO-8601 UTC string.
struct BaselineWindowRow {
  std::string camera_id;
  std::string zone_id;
  std::string class_name;
  std::string window_start_utc;
  int object_count = 0;
  double max_dwell = 0.0;
  double mean_speed = 0.0;
};

// Per (camera, zone, class, zone_hash) metadata: warm-up start and last drift
// adaptation local date ("YYYY-MM-DD").
struct BaselineMetaRow {
  std::string camera_id;
  std::string zone_id;
  std::string class_name;
  std::string zone_hash;
  std::string first_seen_utc;
  std::optional<std::string> last_drift_date;
};

struct BaselineResetCounts {
  int stats_rows = 0;
  int window_rows = 0;
  int meta_rows = 0;
};

// SQLite repository for stats_hourly, baseline_windows and baseline_meta. The
// caller owns the Database connection and must have applied the schema
// migrations. Thread safety is provided by the caller (BaselineService).
class BaselineRepo {
 public:
  explicit BaselineRepo(store::Database& db) : db_(&db) {}

  core::Result<std::optional<BaselineStatsRow>> get_stats(
      const BaselineBucketKey& key) const;
  core::Status upsert_stats(const BaselineStatsRow& row) const;
  core::Status upsert_stats_batch(const std::vector<BaselineStatsRow>& rows) const;
  core::Result<std::vector<BaselineStatsRow>> list_stats(
      std::string_view camera_id, std::string_view zone_id, std::string_view class_name,
      std::string_view zone_hash) const;
  core::Result<std::vector<BaselineStatsRow>> list_all_stats() const;

  core::Result<std::optional<BaselineMetaRow>> get_meta(std::string_view camera_id,
                                                        std::string_view zone_id,
                                                        std::string_view class_name,
                                                        std::string_view zone_hash) const;
  core::Status upsert_meta(const BaselineMetaRow& row) const;
  core::Result<std::vector<BaselineMetaRow>> list_meta() const;

  core::Status insert_window(const BaselineWindowRow& row) const;
  core::Status insert_windows(const std::vector<BaselineWindowRow>& rows) const;
  core::Result<std::vector<BaselineWindowRow>> list_windows(
      std::string_view camera_id, std::string_view zone_id, std::string_view class_name,
      std::string_view from_utc_inclusive, std::string_view to_utc_exclusive) const;
  core::Result<int> prune_windows_before(std::string_view utc) const;
  core::Result<int> prune_stats_before(std::string_view utc) const;

  // Called when a zone/class sees a new zone_hash: drops old-hash stats/meta
  // rows and the raw windows belonging to the previous geometry/class set.
  core::Status delete_other_hashes(std::string_view camera_id, std::string_view zone_id,
                                   std::string_view class_name,
                                   std::string_view zone_hash) const;

  // scope: "all", "camera" (needs camera_id) or "zone" (needs zone_id,
  // optionally narrowed by camera_id).
  core::Result<BaselineResetCounts> reset(std::string_view scope,
                                          std::string_view camera_id = {},
                                          std::string_view zone_id = {}) const;

 private:
  store::Database* db_;
};

}  // namespace sentinel::baseline
