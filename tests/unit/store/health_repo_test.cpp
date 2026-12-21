#include "store/health_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "store/migrations.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::CameraHealthRow;
using sentinel::store::Database;
using sentinel::store::HealthRepo;
using sentinel::store::migrate;

class TempDbPath {
 public:
  explicit TempDbPath(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()) + ".db");
  }
  ~TempDbPath() {
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(path_.string() + suffix, ec);
    }
  }
  TempDbPath(const TempDbPath&) = delete;
  TempDbPath& operator=(const TempDbPath&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

Database open_migrated(const TempDbPath& path) {
  auto opened = Database::open(path.path());
  if (!opened) {
    ADD_FAILURE() << "open failed: " << opened.error().describe();
    return Database{};
  }
  auto migrated = migrate(opened.value());
  if (!migrated) {
    ADD_FAILURE() << "migrate failed: " << migrated.error().describe();
  }
  return std::move(opened.value());
}

CameraHealthRow full_row(std::string camera_id) {
  CameraHealthRow row;
  row.camera_id = std::move(camera_id);
  row.state = "streaming";
  row.last_frame_utc = "2026-12-21T08:00:00.000Z";
  row.last_frame_mono_ms = 123456;
  row.actual_analysis_fps = 3.5;
  row.reconnects = 2;
  row.last_error = "stream stalled: no frame for 6000 ms";
  row.updated_at_utc = "2026-12-21T08:00:01.000Z";
  return row;
}

}  // namespace

TEST(HealthRepoTest, UpsertAndGetRoundTrip) {
  TempDbPath db_path("health_roundtrip");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  const CameraHealthRow row = full_row("cam_front");
  const auto upserted = repo.upsert(row);
  ASSERT_TRUE(upserted.ok()) << upserted.error().describe();

  const auto fetched = repo.get("cam_front");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  ASSERT_TRUE(fetched.value().has_value());
  const CameraHealthRow& stored = fetched.value().value();
  EXPECT_EQ(stored.camera_id, "cam_front");
  EXPECT_EQ(stored.state, "streaming");
  EXPECT_EQ(stored.last_frame_utc, row.last_frame_utc);
  EXPECT_EQ(stored.last_frame_mono_ms, row.last_frame_mono_ms);
  EXPECT_EQ(stored.actual_analysis_fps, row.actual_analysis_fps);
  EXPECT_EQ(stored.reconnects, 2);
  EXPECT_EQ(stored.last_error, row.last_error);
  EXPECT_EQ(stored.updated_at_utc, row.updated_at_utc);
}

TEST(HealthRepoTest, StoresOptionalFieldsAsNull) {
  TempDbPath db_path("health_nulls");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  CameraHealthRow row;
  row.camera_id = "cam_never_seen";
  row.state = "connecting";
  row.reconnects = 0;
  row.updated_at_utc = "2026-12-21T08:00:00.000Z";
  ASSERT_TRUE(repo.upsert(row).ok());

  const auto fetched = repo.get("cam_never_seen");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  ASSERT_TRUE(fetched.value().has_value());
  const CameraHealthRow& stored = fetched.value().value();
  EXPECT_EQ(stored.state, "connecting");
  EXPECT_FALSE(stored.last_frame_utc.has_value());
  EXPECT_FALSE(stored.last_frame_mono_ms.has_value());
  EXPECT_FALSE(stored.actual_analysis_fps.has_value());
  EXPECT_EQ(stored.reconnects, 0);
  EXPECT_FALSE(stored.last_error.has_value());
}

TEST(HealthRepoTest, UpsertReplacesExistingRow) {
  TempDbPath db_path("health_replace");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  ASSERT_TRUE(repo.upsert(full_row("cam1")).ok());

  CameraHealthRow updated;
  updated.camera_id = "cam1";
  updated.state = "failed_auth";
  updated.reconnects = 5;
  updated.last_error = "401 Unauthorized";
  updated.updated_at_utc = "2026-12-21T09:00:00.000Z";
  ASSERT_TRUE(repo.upsert(updated).ok());

  const auto listed = repo.list();
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 1U);
  const CameraHealthRow& stored = listed.value().front();
  EXPECT_EQ(stored.state, "failed_auth");
  EXPECT_EQ(stored.reconnects, 5);
  EXPECT_EQ(stored.last_error, "401 Unauthorized");
  EXPECT_EQ(stored.updated_at_utc, updated.updated_at_utc);
  EXPECT_FALSE(stored.last_frame_utc.has_value());
  EXPECT_FALSE(stored.actual_analysis_fps.has_value());
}

TEST(HealthRepoTest, ListOrdersByCameraId) {
  TempDbPath db_path("health_list");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  ASSERT_TRUE(repo.upsert(full_row("cam_b")).ok());
  ASSERT_TRUE(repo.upsert(full_row("cam_a")).ok());
  ASSERT_TRUE(repo.upsert(full_row("cam_c")).ok());

  const auto listed = repo.list();
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 3U);
  EXPECT_EQ(listed.value()[0].camera_id, "cam_a");
  EXPECT_EQ(listed.value()[1].camera_id, "cam_b");
  EXPECT_EQ(listed.value()[2].camera_id, "cam_c");
}

TEST(HealthRepoTest, GetMissingCameraReturnsNullopt) {
  TempDbPath db_path("health_missing");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  const auto fetched = repo.get("nope");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  EXPECT_FALSE(fetched.value().has_value());
}

TEST(HealthRepoTest, RejectsEmptyCameraIdAndState) {
  TempDbPath db_path("health_validation");
  Database db = open_migrated(db_path);
  HealthRepo repo(db);

  CameraHealthRow row = full_row("");
  auto result = repo.upsert(row);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::invalid_argument);

  row = full_row("cam1");
  row.state.clear();
  result = repo.upsert(row);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::invalid_argument);
}

TEST(HealthRepoTest, MissingTableIsDbError) {
  TempDbPath db_path("health_notable");
  auto opened = Database::open(db_path.path());
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database db = std::move(opened.value());
  HealthRepo repo(db);

  const auto upserted = repo.upsert(full_row("cam1"));
  ASSERT_FALSE(upserted.ok());
  EXPECT_EQ(upserted.error().code, ErrorCode::db_error);

  const auto fetched = repo.get("cam1");
  ASSERT_FALSE(fetched.ok());
  EXPECT_EQ(fetched.error().code, ErrorCode::db_error);

  const auto listed = repo.list();
  ASSERT_FALSE(listed.ok());
  EXPECT_EQ(listed.error().code, ErrorCode::db_error);
}

TEST(HealthRepoTest, RejectsClosedDatabase) {
  Database db;
  HealthRepo repo(db);

  const auto upserted = repo.upsert(full_row("cam1"));
  ASSERT_FALSE(upserted.ok());
  EXPECT_EQ(upserted.error().code, ErrorCode::db_error);

  const auto fetched = repo.get("cam1");
  ASSERT_FALSE(fetched.ok());
  EXPECT_EQ(fetched.error().code, ErrorCode::db_error);

  const auto listed = repo.list();
  ASSERT_FALSE(listed.ok());
  EXPECT_EQ(listed.error().code, ErrorCode::db_error);
}

TEST(HealthRepoTest, PersistsAcrossReopen) {
  TempDbPath db_path("health_reopen");
  {
    Database db = open_migrated(db_path);
    HealthRepo repo(db);
    ASSERT_TRUE(repo.upsert(full_row("cam_persist")).ok());
  }
  auto reopened = Database::open(db_path.path());
  ASSERT_TRUE(reopened.ok()) << reopened.error().describe();
  HealthRepo repo(reopened.value());
  const auto fetched = repo.get("cam_persist");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  ASSERT_TRUE(fetched.value().has_value());
  EXPECT_EQ(fetched.value()->state, "streaming");
  EXPECT_EQ(fetched.value()->reconnects, 2);
}
