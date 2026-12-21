#include "store/event_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <utility>

#include "store/migrations.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::Database;
using sentinel::store::EventRecord;
using sentinel::store::EventRepo;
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

EventRecord make_event(std::string id, std::string camera_id, std::string started_at_utc) {
  EventRecord record;
  record.id = std::move(id);
  record.camera_id = std::move(camera_id);
  record.zone_id = "loading_bay_2";
  record.rule_id = "r_after_hours_bay2";
  record.rule_name = "After-hours intrusion in Loading Bay 2";
  record.rule_type = "zone_presence";
  record.severity = "high";
  record.score = 0.8125;
  record.reason = "track person inside zone 'loading_bay_2' for 3.00s";
  record.started_at_utc = std::move(started_at_utc);
  record.subjects_json = R"([{"track_id":7,"class":"person"}])";
  record.metrics_json = R"({"dwell_seconds":3.0,"zone_id":"loading_bay_2"})";
  record.model_id = "dfine_nano_coco_v1";
  record.config_version = 1;
  record.created_at_utc = "2026-06-20T22:00:01.000Z";
  record.updated_at_utc = "2026-06-20T22:00:01.000Z";
  return record;
}

}  // namespace

TEST(EventRepoTest, InsertAndGetRoundTrip) {
  TempDbPath db_path("events_roundtrip");
  Database db = open_migrated(db_path);
  EventRepo repo(db);

  const EventRecord record = make_event("evt_01", "yard_cam_04", "2026-06-20T22:00:00.000Z");
  ASSERT_TRUE(repo.insert(record).ok());

  const auto fetched = repo.get("evt_01");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  ASSERT_TRUE(fetched.value().has_value());
  const EventRecord& stored = fetched.value().value();
  EXPECT_EQ(stored.id, "evt_01");
  EXPECT_EQ(stored.camera_id, "yard_cam_04");
  EXPECT_EQ(stored.zone_id, "loading_bay_2");
  EXPECT_EQ(stored.rule_id, "r_after_hours_bay2");
  EXPECT_EQ(stored.rule_name, "After-hours intrusion in Loading Bay 2");
  EXPECT_EQ(stored.rule_type, "zone_presence");
  EXPECT_EQ(stored.severity, "high");
  EXPECT_EQ(stored.event_state, "active");
  EXPECT_EQ(stored.operator_status, "unreviewed");
  ASSERT_TRUE(stored.score.has_value());
  EXPECT_DOUBLE_EQ(*stored.score, 0.8125);
  EXPECT_EQ(stored.reason, record.reason);
  EXPECT_EQ(stored.started_at_utc, "2026-06-20T22:00:00.000Z");
  EXPECT_FALSE(stored.closed_at_utc.has_value());
  EXPECT_EQ(stored.subjects_json, record.subjects_json);
  EXPECT_EQ(stored.metrics_json, record.metrics_json);
  EXPECT_EQ(stored.model_id, "dfine_nano_coco_v1");
  EXPECT_EQ(stored.config_version, 1);
  EXPECT_EQ(stored.created_at_utc, record.created_at_utc);
  EXPECT_EQ(stored.updated_at_utc, record.updated_at_utc);
}

TEST(EventRepoTest, StoresOptionalFieldsAsNull) {
  TempDbPath db_path("events_nulls");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  EventRecord record;
  record.id = "evt_null";
  record.camera_id = "cam1";
  record.rule_id = "r1";
  record.rule_name = "Rule 1";
  record.rule_type = "loitering";
  record.severity = "low";
  record.started_at_utc = "2026-06-20T22:00:00.000Z";
  record.created_at_utc = "2026-06-20T22:00:00.000Z";
  record.updated_at_utc = "2026-06-20T22:00:00.000Z";
  ASSERT_TRUE(repo.insert(record).ok());

  const auto fetched = repo.get("evt_null");
  ASSERT_TRUE(fetched.ok());
  ASSERT_TRUE(fetched.value().has_value());
  const EventRecord& stored = fetched.value().value();
  EXPECT_FALSE(stored.zone_id.has_value());
  EXPECT_FALSE(stored.score.has_value());
  EXPECT_FALSE(stored.reason.has_value());
  EXPECT_FALSE(stored.closed_at_utc.has_value());
  EXPECT_FALSE(stored.subjects_json.has_value());
  EXPECT_FALSE(stored.metrics_json.has_value());
  EXPECT_FALSE(stored.model_id.has_value());
  EXPECT_FALSE(stored.config_version.has_value());
}

TEST(EventRepoTest, UpdatesProgressAndClosesEvents) {
  TempDbPath db_path("events_update");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  ASSERT_TRUE(repo.insert(make_event("evt_02", "cam1", "2026-06-20T22:00:00.000Z")).ok());

  const auto updated = repo.update_progress("evt_02", "critical", 0.93, "escalated",
                                           R"({"dwell_seconds":12.0})", R"([9])",
                                           "2026-06-20T22:00:10.000Z");
  ASSERT_TRUE(updated.ok()) << updated.error().describe();
  auto fetched = repo.get("evt_02");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->severity, "critical");
  EXPECT_DOUBLE_EQ(*fetched.value()->score, 0.93);
  EXPECT_EQ(fetched.value()->reason, "escalated");
  EXPECT_EQ(fetched.value()->metrics_json, R"({"dwell_seconds":12.0})");
  EXPECT_EQ(fetched.value()->subjects_json, R"([9])");
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-06-20T22:00:10.000Z");
  EXPECT_EQ(fetched.value()->event_state, "active");

  const auto closed = repo.close("evt_02", "2026-06-20T22:00:20.000Z");
  ASSERT_TRUE(closed.ok()) << closed.error().describe();
  fetched = repo.get("evt_02");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->event_state, "closed");
  ASSERT_TRUE(fetched.value()->closed_at_utc.has_value());
  EXPECT_EQ(*fetched.value()->closed_at_utc, "2026-06-20T22:00:20.000Z");
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-06-20T22:00:20.000Z");

  const auto missing_update = repo.update_progress("missing", "low", std::nullopt, "", "{}", "[]",
                                                   "2026-06-20T22:00:00.000Z");
  ASSERT_FALSE(missing_update.ok());
  EXPECT_EQ(missing_update.error().code, ErrorCode::not_found);
  const auto missing_close = repo.close("missing", "2026-06-20T22:00:00.000Z");
  ASSERT_FALSE(missing_close.ok());
  EXPECT_EQ(missing_close.error().code, ErrorCode::not_found);
}

TEST(EventRepoTest, ValidatesInsertsAndSurfacesConstraintErrors) {
  TempDbPath db_path("events_validation");
  Database db = open_migrated(db_path);
  EventRepo repo(db);

  EventRecord invalid = make_event("", "cam1", "2026-06-20T22:00:00.000Z");
  auto result = repo.insert(invalid);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::invalid_argument);

  invalid = make_event("evt_bad", "cam1", "2026-06-20T22:00:00.000Z");
  invalid.severity = "urgent";
  result = repo.insert(invalid);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::db_error);  // CHECK constraint

  ASSERT_TRUE(repo.insert(make_event("evt_dup", "cam1", "2026-06-20T22:00:00.000Z")).ok());
  result = repo.insert(make_event("evt_dup", "cam1", "2026-06-20T22:00:00.000Z"));
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::db_error);

  const auto missing = repo.get("does_not_exist");
  ASSERT_TRUE(missing.ok());
  EXPECT_FALSE(missing.value().has_value());
}

TEST(EventRepoTest, ListsByCameraWithLimitAndListsActiveEvents) {
  TempDbPath db_path("events_list");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  ASSERT_TRUE(repo.insert(make_event("evt_a1", "cam_a", "2026-06-20T22:00:00.000Z")).ok());
  ASSERT_TRUE(repo.insert(make_event("evt_a2", "cam_a", "2026-06-20T22:00:05.000Z")).ok());
  ASSERT_TRUE(repo.insert(make_event("evt_a3", "cam_a", "2026-06-20T22:00:10.000Z")).ok());
  ASSERT_TRUE(repo.insert(make_event("evt_b1", "cam_b", "2026-06-20T22:00:15.000Z")).ok());
  ASSERT_TRUE(repo.close("evt_a2", "2026-06-20T22:00:30.000Z").ok());

  const auto listed = repo.list_by_camera("cam_a", 2);
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 2U);
  EXPECT_EQ(listed.value()[0].id, "evt_a3");
  EXPECT_EQ(listed.value()[1].id, "evt_a2");

  const auto active = repo.list_active();
  ASSERT_TRUE(active.ok()) << active.error().describe();
  ASSERT_EQ(active.value().size(), 3U);
  for (const EventRecord& record : active.value()) {
    EXPECT_EQ(record.event_state, "active");
    EXPECT_NE(record.id, "evt_a2");
  }
}

TEST(EventRepoTest, RejectsClosedDatabase) {
  Database db;
  EventRepo repo(db);
  EXPECT_EQ(repo.insert(make_event("evt_x", "cam1", "2026-06-20T22:00:00.000Z")).error().code,
            ErrorCode::db_error);
  EXPECT_EQ(repo.update_progress("evt_x", "low", std::nullopt, "", "{}", "[]", "t").error().code,
            ErrorCode::db_error);
  EXPECT_EQ(repo.close("evt_x", "t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.get("evt_x").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.list_by_camera("cam1").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.list_active().error().code, ErrorCode::db_error);
}
