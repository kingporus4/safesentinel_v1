#include "baseline/baseline_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace {

using namespace sentinel::baseline;
using sentinel::store::Database;
using sentinel::store::migrate;

class TempDb {
 public:
  explicit TempDb(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_baseline_" + tag + "_" + std::to_string(stamp) + "_" +
             std::to_string(device()) + ".db");
    auto opened = Database::open(path());
    if (!opened) {
      throw std::runtime_error(opened.error().describe());
    }
    db_ = std::make_unique<Database>(std::move(opened.value()));
    const auto migrated = migrate(*db_);
    if (!migrated) {
      throw std::runtime_error(migrated.error().describe());
    }
  }
  ~TempDb() {
    if (db_) {
      (void)db_->close();
    }
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(path_.string() + suffix, ec);
    }
  }
  TempDb(const TempDb&) = delete;
  TempDb& operator=(const TempDb&) = delete;

  [[nodiscard]] Database& db() { return *db_; }
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
  std::unique_ptr<Database> db_;
};

BaselineBucketKey key(const std::string& camera, const std::string& zone,
                      const std::string& class_name, int dow, int hour,
                      const std::string& hash = "abcdef012345") {
  return BaselineBucketKey{camera, zone, class_name, dow, hour, hash};
}

BaselineStatsRow stats_row(const BaselineBucketKey& bucket, std::uint64_t n, double mean,
                           double m2, const std::string& updated = "2026-12-21T10:00:00.000Z") {
  BaselineStatsRow row;
  row.key = bucket;
  row.n = n;
  row.count_mean = mean;
  row.count_m2 = m2;
  row.dwell_mean = mean * 2.0;
  row.dwell_m2 = m2 * 2.0;
  row.speed_mean = mean * 0.1;
  row.speed_m2 = m2 * 0.1;
  row.updated_at_utc = updated;
  return row;
}

BaselineMetaRow meta_row(const std::string& camera, const std::string& zone,
                         const std::string& class_name, const std::string& hash,
                         const std::string& first_seen = "2026-12-20T00:00:00.000Z") {
  BaselineMetaRow row;
  row.camera_id = camera;
  row.zone_id = zone;
  row.class_name = class_name;
  row.zone_hash = hash;
  row.first_seen_utc = first_seen;
  return row;
}

BaselineWindowRow window_row(const std::string& camera, const std::string& zone,
                             const std::string& class_name, const std::string& start,
                             int count) {
  BaselineWindowRow row;
  row.camera_id = camera;
  row.zone_id = zone;
  row.class_name = class_name;
  row.window_start_utc = start;
  row.object_count = count;
  row.max_dwell = static_cast<double>(count) * 3.0;
  row.mean_speed = 0.02;
  return row;
}

TEST(BaselineRepoTest, StatsRoundTripUpsertBatchAndList) {
  TempDb temp("stats");
  BaselineRepo repo(temp.db());

  const auto missing = repo.get_stats(key("cam_1", "bay", "person", 0, 9));
  ASSERT_TRUE(missing.ok()) << missing.error().describe();
  EXPECT_FALSE(missing.value().has_value());

  const auto row = stats_row(key("cam_1", "bay", "person", 0, 9), 14, 3.5, 12.25);
  ASSERT_TRUE(repo.upsert_stats(row).ok());

  const auto loaded = repo.get_stats(row.key);
  ASSERT_TRUE(loaded.ok()) << loaded.error().describe();
  ASSERT_TRUE(loaded.value().has_value());
  EXPECT_EQ(loaded.value()->key.camera_id, "cam_1");
  EXPECT_EQ(loaded.value()->key.zone_id, "bay");
  EXPECT_EQ(loaded.value()->key.class_name, "person");
  EXPECT_EQ(loaded.value()->key.dow_local, 0);
  EXPECT_EQ(loaded.value()->key.hour_local, 9);
  EXPECT_EQ(loaded.value()->key.zone_hash, "abcdef012345");
  EXPECT_EQ(loaded.value()->n, 14U);
  EXPECT_DOUBLE_EQ(loaded.value()->count_mean, 3.5);
  EXPECT_DOUBLE_EQ(loaded.value()->count_m2, 12.25);
  EXPECT_DOUBLE_EQ(loaded.value()->dwell_mean, 7.0);
  EXPECT_DOUBLE_EQ(loaded.value()->speed_m2, 1.225);
  EXPECT_EQ(loaded.value()->updated_at_utc, "2026-12-21T10:00:00.000Z");

  // Upsert replaces the row for the same primary key.
  ASSERT_TRUE(repo
                  .upsert_stats(stats_row(row.key, 15, 3.6, 13.0,
                                          "2026-12-21T10:01:00.000Z"))
                  .ok());
  const auto replaced = repo.get_stats(row.key);
  ASSERT_TRUE(replaced.ok());
  ASSERT_TRUE(replaced.value().has_value());
  EXPECT_EQ(replaced.value()->n, 15U);
  EXPECT_DOUBLE_EQ(replaced.value()->count_mean, 3.6);
  EXPECT_EQ(replaced.value()->updated_at_utc, "2026-12-21T10:01:00.000Z");

  // Batch upsert commits every row and list_stats returns deterministic order.
  const std::vector<BaselineStatsRow> batch = {
      stats_row(key("cam_1", "bay", "person", 0, 9), 16, 3.7, 13.5),
      stats_row(key("cam_1", "bay", "person", 1, 8), 2, 1.0, 0.0),
      stats_row(key("cam_1", "bay", "person", 0, 8), 1, 0.0, 0.0),
  };
  ASSERT_TRUE(repo.upsert_stats_batch(batch).ok());
  const auto listed = repo.list_stats("cam_1", "bay", "person", "abcdef012345");
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 3U);
  EXPECT_EQ(listed.value()[0].key.dow_local, 0);
  EXPECT_EQ(listed.value()[0].key.hour_local, 8);
  EXPECT_EQ(listed.value()[1].key.dow_local, 0);
  EXPECT_EQ(listed.value()[1].key.hour_local, 9);
  EXPECT_EQ(listed.value()[2].key.dow_local, 1);

  const auto all = repo.list_all_stats();
  ASSERT_TRUE(all.ok());
  EXPECT_EQ(all.value().size(), 3U);
}

TEST(BaselineRepoTest, MetaRoundTripAndDriftDateUpdate) {
  TempDb temp("meta");
  BaselineRepo repo(temp.db());

  const auto missing = repo.get_meta("cam_1", "bay", "person", "hash_a");
  ASSERT_TRUE(missing.ok());
  EXPECT_FALSE(missing.value().has_value());

  BaselineMetaRow row = meta_row("cam_1", "bay", "person", "hash_a");
  ASSERT_TRUE(repo.upsert_meta(row).ok());
  auto loaded = repo.get_meta("cam_1", "bay", "person", "hash_a");
  ASSERT_TRUE(loaded.ok());
  ASSERT_TRUE(loaded.value().has_value());
  EXPECT_EQ(loaded.value()->first_seen_utc, "2026-12-20T00:00:00.000Z");
  EXPECT_FALSE(loaded.value()->last_drift_date.has_value());

  row.last_drift_date = "2026-12-21";
  ASSERT_TRUE(repo.upsert_meta(row).ok());
  loaded = repo.get_meta("cam_1", "bay", "person", "hash_a");
  ASSERT_TRUE(loaded.ok());
  ASSERT_TRUE(loaded.value().has_value());
  EXPECT_EQ(loaded.value()->first_seen_utc, "2026-12-20T00:00:00.000Z");
  ASSERT_TRUE(loaded.value()->last_drift_date.has_value());
  EXPECT_EQ(*loaded.value()->last_drift_date, "2026-12-21");

  ASSERT_TRUE(repo.upsert_meta(meta_row("cam_2", "bay", "person", "hash_b")).ok());
  const auto meta = repo.list_meta();
  ASSERT_TRUE(meta.ok());
  EXPECT_EQ(meta.value().size(), 2U);
}

TEST(BaselineRepoTest, WindowsInsertListUpsertAndPrune) {
  TempDb temp("windows");
  BaselineRepo repo(temp.db());

  ASSERT_TRUE(repo
                  .insert_windows({
                      window_row("cam_1", "bay", "person", "2026-12-20T10:00:00.000Z", 1),
                      window_row("cam_1", "bay", "person", "2026-12-20T10:01:00.000Z", 2),
                      window_row("cam_1", "bay", "person", "2026-12-20T10:02:00.000Z", 3),
                      window_row("cam_1", "bay", "person", "2026-12-20T10:03:00.000Z", 4),
                  })
                  .ok());
  // Same window start replaces the previous row.
  ASSERT_TRUE(
      repo.insert_window(window_row("cam_1", "bay", "person", "2026-12-20T10:02:00.000Z", 9))
          .ok());

  const auto listed = repo.list_windows("cam_1", "bay", "person", "2026-12-20T10:01:00.000Z",
                                        "2026-12-20T10:03:00.000Z");
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 2U);
  EXPECT_EQ(listed.value()[0].window_start_utc, "2026-12-20T10:01:00.000Z");
  EXPECT_EQ(listed.value()[0].object_count, 2);
  EXPECT_DOUBLE_EQ(listed.value()[0].max_dwell, 6.0);
  EXPECT_DOUBLE_EQ(listed.value()[0].mean_speed, 0.02);
  EXPECT_EQ(listed.value()[1].window_start_utc, "2026-12-20T10:02:00.000Z");
  EXPECT_EQ(listed.value()[1].object_count, 9);

  ASSERT_TRUE(repo
                  .insert_window(window_row("cam_2", "bay", "person",
                                            "2026-12-20T10:00:00.000Z", 1))
                  .ok());
  const auto pruned = repo.prune_windows_before("2026-12-20T10:02:00.000Z");
  ASSERT_TRUE(pruned.ok()) << pruned.error().describe();
  EXPECT_EQ(pruned.value(), 3);  // cam_1 10:00, 10:01 and cam_2 10:00
  const auto remaining = repo.list_windows("cam_1", "bay", "person", "2000-01-01T00:00:00.000Z",
                                           "2100-01-01T00:00:00.000Z");
  ASSERT_TRUE(remaining.ok());
  ASSERT_EQ(remaining.value().size(), 2U);
  EXPECT_EQ(remaining.value()[0].window_start_utc, "2026-12-20T10:02:00.000Z");
  EXPECT_EQ(remaining.value()[1].window_start_utc, "2026-12-20T10:03:00.000Z");
}

TEST(BaselineRepoTest, DeleteOtherHashesResetsZoneBucketsAndWindows) {
  TempDb temp("hash");
  BaselineRepo repo(temp.db());

  ASSERT_TRUE(repo.upsert_stats(stats_row(key("cam_1", "bay", "person", 0, 0, "oldhash00000"),
                                          5, 1.0, 0.0))
                  .ok());
  ASSERT_TRUE(repo.upsert_meta(meta_row("cam_1", "bay", "person", "oldhash00000")).ok());
  ASSERT_TRUE(repo.upsert_meta(meta_row("cam_1", "bay", "truck", "oldhash00000")).ok());
  ASSERT_TRUE(repo.upsert_stats(stats_row(key("cam_1", "bay", "truck", 0, 0, "oldhash00000"),
                                          5, 1.0, 0.0))
                  .ok());
  ASSERT_TRUE(repo
                  .insert_window(window_row("cam_1", "bay", "person",
                                            "2026-12-20T10:00:00.000Z", 1))
                  .ok());

  // Same hash: nothing is removed.
  ASSERT_TRUE(repo.delete_other_hashes("cam_1", "bay", "person", "oldhash00000").ok());
  EXPECT_TRUE(repo.get_stats(key("cam_1", "bay", "person", 0, 0, "oldhash00000")).value().has_value());
  EXPECT_EQ(repo
                .list_windows("cam_1", "bay", "person", "2000-01-01T00:00:00.000Z",
                              "2100-01-01T00:00:00.000Z")
                .value()
                .size(),
            1U);

  // New hash for person: person stats/meta/windows reset; truck untouched.
  ASSERT_TRUE(repo.delete_other_hashes("cam_1", "bay", "person", "newhash00000").ok());
  EXPECT_FALSE(
      repo.get_stats(key("cam_1", "bay", "person", 0, 0, "oldhash00000")).value().has_value());
  EXPECT_FALSE(repo.get_meta("cam_1", "bay", "person", "oldhash00000").value().has_value());
  EXPECT_TRUE(repo
                  .list_windows("cam_1", "bay", "person", "2000-01-01T00:00:00.000Z",
                                "2100-01-01T00:00:00.000Z")
                  .value()
                  .empty());
  EXPECT_TRUE(
      repo.get_stats(key("cam_1", "bay", "truck", 0, 0, "oldhash00000")).value().has_value());
  EXPECT_TRUE(repo.get_meta("cam_1", "bay", "truck", "oldhash00000").value().has_value());
}

TEST(BaselineRepoTest, ResetScopesAndValidation) {
  TempDb temp("reset");
  BaselineRepo repo(temp.db());
  for (const char* camera : {"cam_1", "cam_2"}) {
    for (const char* zone : {"bay", "lane"}) {
      ASSERT_TRUE(repo
                      .upsert_stats(stats_row(key(camera, zone, "person", 0, 0, "hash00000000"),
                                              1, 0.0, 0.0))
                      .ok());
      ASSERT_TRUE(repo.upsert_meta(meta_row(camera, zone, "person", "hash00000000")).ok());
      ASSERT_TRUE(repo
                      .insert_window(window_row(camera, zone, "person",
                                                "2026-12-20T10:00:00.000Z", 0))
                      .ok());
    }
  }

  const auto missing_camera = repo.reset("camera");
  EXPECT_FALSE(missing_camera.ok());
  EXPECT_EQ(missing_camera.error().code, sentinel::core::ErrorCode::invalid_argument);
  const auto missing_zone = repo.reset("zone", "cam_1");
  EXPECT_FALSE(missing_zone.ok());
  const auto bad_scope = repo.reset("subject");
  EXPECT_FALSE(bad_scope.ok());

  const auto camera_reset = repo.reset("camera", "cam_1");
  ASSERT_TRUE(camera_reset.ok()) << camera_reset.error().describe();
  EXPECT_EQ(camera_reset.value().stats_rows, 2);
  EXPECT_EQ(camera_reset.value().window_rows, 2);
  EXPECT_EQ(camera_reset.value().meta_rows, 2);
  EXPECT_TRUE(repo.list_stats("cam_1", "bay", "person", "hash00000000").value().empty());
  EXPECT_EQ(repo.list_all_stats().value().size(), 2U);

  const auto zone_reset = repo.reset("zone", "cam_2", "bay");
  ASSERT_TRUE(zone_reset.ok()) << zone_reset.error().describe();
  EXPECT_EQ(zone_reset.value().stats_rows, 1);
  EXPECT_EQ(zone_reset.value().window_rows, 1);
  EXPECT_EQ(zone_reset.value().meta_rows, 1);
  EXPECT_TRUE(repo.list_stats("cam_2", "bay", "person", "hash00000000").value().empty());
  EXPECT_EQ(repo.list_stats("cam_2", "lane", "person", "hash00000000").value().size(), 1U);

  const auto all_reset = repo.reset("all");
  ASSERT_TRUE(all_reset.ok()) << all_reset.error().describe();
  EXPECT_EQ(all_reset.value().stats_rows, 1);
  EXPECT_EQ(all_reset.value().window_rows, 1);
  EXPECT_EQ(all_reset.value().meta_rows, 1);
  EXPECT_TRUE(repo.list_all_stats().value().empty());
  EXPECT_TRUE(repo.list_meta().value().empty());
}

}  // namespace
