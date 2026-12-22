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
using sentinel::store::EventFeedbackRecord;
using sentinel::store::EventQuery;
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

TEST(EventRepoTest, PersistsEvidenceAndNotificationColumns) {
  TempDbPath db_path("events_evidence_columns");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  EventRecord record = make_event("evt_ev", "cam1", "2026-12-20T21:14:03.212Z");
  record.started_at_local = "2026-12-21T02:44:03.212+05:30";
  record.snapshot_path = "snapshots/2026/12/21/evt_ev.jpg";
  record.clip_path = "clips/2026/12/21/evt_ev.mp4";
  record.clip_status = "ready";
  record.notified = true;
  record.acknowledged_at_utc = "2026-12-20T21:20:00.000Z";
  record.acknowledged_by = "operator1";
  ASSERT_TRUE(repo.insert(record).ok());

  const auto fetched = repo.get("evt_ev");
  ASSERT_TRUE(fetched.ok()) << fetched.error().describe();
  ASSERT_TRUE(fetched.value().has_value());
  const EventRecord& stored = fetched.value().value();
  EXPECT_EQ(stored.started_at_local, "2026-12-21T02:44:03.212+05:30");
  EXPECT_EQ(stored.snapshot_path, "snapshots/2026/12/21/evt_ev.jpg");
  EXPECT_EQ(stored.clip_path, "clips/2026/12/21/evt_ev.mp4");
  EXPECT_EQ(stored.clip_status, "ready");
  EXPECT_TRUE(stored.notified);
  EXPECT_EQ(stored.acknowledged_at_utc, "2026-12-20T21:20:00.000Z");
  EXPECT_EQ(stored.acknowledged_by, "operator1");

  // Defaults for a fresh event.
  ASSERT_TRUE(repo.insert(make_event("evt_defaults", "cam1", "2026-12-20T21:14:04.000Z")).ok());
  const auto defaults = repo.get("evt_defaults");
  ASSERT_TRUE(defaults.ok() && defaults.value().has_value());
  EXPECT_FALSE(defaults.value()->snapshot_path.has_value());
  EXPECT_FALSE(defaults.value()->clip_path.has_value());
  EXPECT_EQ(defaults.value()->clip_status, "pending");
  EXPECT_FALSE(defaults.value()->notified);
  EXPECT_FALSE(defaults.value()->started_at_local.has_value());
  EXPECT_FALSE(defaults.value()->acknowledged_at_utc.has_value());
}

TEST(EventRepoTest, UpdatesEvidenceStateAndClearsPaths) {
  TempDbPath db_path("events_evidence_updates");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  ASSERT_TRUE(repo.insert(make_event("evt_u", "cam1", "2026-12-20T21:14:03.212Z")).ok());

  ASSERT_TRUE(
      repo.set_snapshot_path("evt_u", "snapshots/2026/12/21/evt_u.jpg", "2026-12-20T21:14:04.000Z")
          .ok());
  ASSERT_TRUE(repo
                  .set_clip_result("evt_u", "ready", "clips/2026/12/21/evt_u.mp4",
                                   "2026-12-20T21:14:20.000Z")
                  .ok());
  ASSERT_TRUE(repo.set_notified("evt_u", true, "2026-12-20T21:14:21.000Z").ok());
  auto fetched = repo.get("evt_u");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->snapshot_path, "snapshots/2026/12/21/evt_u.jpg");
  EXPECT_EQ(fetched.value()->clip_path, "clips/2026/12/21/evt_u.mp4");
  EXPECT_EQ(fetched.value()->clip_status, "ready");
  EXPECT_TRUE(fetched.value()->notified);
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-12-20T21:14:21.000Z");

  ASSERT_TRUE(repo
                  .set_clip_result("evt_u", "skipped_disk_pressure", std::nullopt,
                                   "2026-12-20T21:14:22.000Z")
                  .ok());
  fetched = repo.get("evt_u");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->clip_status, "skipped_disk_pressure");
  EXPECT_FALSE(fetched.value()->clip_path.has_value());

  ASSERT_TRUE(
      repo.clear_evidence_paths("evt_u", true, true, "2026-12-20T21:15:00.000Z").ok());
  fetched = repo.get("evt_u");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_FALSE(fetched.value()->snapshot_path.has_value());
  EXPECT_FALSE(fetched.value()->clip_path.has_value());
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-12-20T21:15:00.000Z");

  ASSERT_TRUE(repo.set_notified("evt_u", false, "2026-12-20T21:15:01.000Z").ok());
  fetched = repo.get("evt_u");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_FALSE(fetched.value()->notified);

  const auto missing = repo.set_snapshot_path("missing", "snapshots/x.jpg", "t");
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.error().code, ErrorCode::not_found);
  const auto missing_clip = repo.set_clip_result("missing", "failed", std::nullopt, "t");
  ASSERT_FALSE(missing_clip.ok());
  EXPECT_EQ(missing_clip.error().code, ErrorCode::not_found);
  const auto empty_status = repo.set_clip_result("evt_u", "", std::nullopt, "t");
  ASSERT_FALSE(empty_status.ok());
  EXPECT_EQ(empty_status.error().code, ErrorCode::invalid_argument);
}

TEST(EventRepoTest, ListsEventsWithSnapshotForDiskPressurePurge) {
  TempDbPath db_path("events_snapshot_purge_order");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  EventRecord critical = make_event("evt_snap_critical", "cam1", "2026-12-20T21:00:00.000Z");
  critical.severity = "critical";
  EventRecord low_newer = make_event("evt_snap_low_newer", "cam1", "2026-12-20T21:05:00.000Z");
  low_newer.severity = "low";
  EventRecord low_oldest = make_event("evt_snap_low_oldest", "cam1", "2026-12-20T21:01:00.000Z");
  low_oldest.severity = "low";
  ASSERT_TRUE(repo.insert(critical).ok());
  ASSERT_TRUE(repo.insert(low_newer).ok());
  ASSERT_TRUE(repo.insert(low_oldest).ok());
  ASSERT_TRUE(
      repo.set_snapshot_path("evt_snap_critical", "snapshots/2026/12/21/evt_snap_critical.jpg", "t")
          .ok());
  ASSERT_TRUE(
      repo.set_snapshot_path("evt_snap_low_newer", "snapshots/2026/12/21/evt_snap_low_newer.jpg",
                             "t")
          .ok());
  ASSERT_TRUE(
      repo.set_snapshot_path("evt_snap_low_oldest", "snapshots/2026/12/21/evt_snap_low_oldest.jpg",
                             "t")
          .ok());

  const auto listed = repo.list_events_with_snapshot();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 3U);
  EXPECT_EQ(listed.value()[0].id, "evt_snap_low_oldest");
  EXPECT_EQ(listed.value()[1].id, "evt_snap_low_newer");
  EXPECT_EQ(listed.value()[2].id, "evt_snap_critical");
}

TEST(EventRepoTest, StartupRecoveryClosesActiveEventsAndFailsInterruptedClips) {
  TempDbPath db_path("events_recovery");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  EventRecord first = make_event("evt_r1", "cam1", "2026-12-20T21:00:00.000Z");
  first.updated_at_utc = "2026-12-20T21:00:05.000Z";
  EventRecord second = make_event("evt_r2", "cam2", "2026-12-20T21:00:10.000Z");
  second.updated_at_utc = "2026-12-20T21:00:15.000Z";
  EventRecord already_closed = make_event("evt_r3", "cam2", "2026-12-20T20:59:00.000Z");
  ASSERT_TRUE(repo.insert(first).ok());
  ASSERT_TRUE(repo.insert(second).ok());
  ASSERT_TRUE(repo.insert(already_closed).ok());
  ASSERT_TRUE(repo.close("evt_r3", "2026-12-20T20:59:30.000Z").ok());
  ASSERT_TRUE(
      repo.set_clip_result("evt_r3", "ready", "clips/2026/12/20/evt_r3.mp4", "2026-12-20T20:59:40.000Z")
          .ok());
  ASSERT_TRUE(repo
                  .set_clip_result("evt_r1", "ready", "clips/2026/12/20/evt_r1.mp4",
                                   "2026-12-20T21:00:06.000Z")
                  .ok());

  const auto closed_active = repo.close_active_events("2026-12-20T22:00:00.000Z");
  ASSERT_TRUE(closed_active.ok()) << closed_active.error().describe();
  EXPECT_EQ(closed_active.value(), 2);

  const auto first_after = repo.get("evt_r1");
  ASSERT_TRUE(first_after.ok() && first_after.value().has_value());
  EXPECT_EQ(first_after.value()->event_state, "closed");
  ASSERT_TRUE(first_after.value()->closed_at_utc.has_value());
  EXPECT_EQ(*first_after.value()->closed_at_utc, "2026-12-20T21:00:06.000Z");
  EXPECT_EQ(first_after.value()->updated_at_utc, "2026-12-20T22:00:00.000Z");
  const auto second_after = repo.get("evt_r2");
  ASSERT_TRUE(second_after.ok() && second_after.value().has_value());
  ASSERT_TRUE(second_after.value()->closed_at_utc.has_value());
  EXPECT_EQ(*second_after.value()->closed_at_utc, "2026-12-20T21:00:15.000Z");
  const auto closed_after = repo.get("evt_r3");
  ASSERT_TRUE(closed_after.ok() && closed_after.value().has_value());
  EXPECT_EQ(closed_after.value()->closed_at_utc, "2026-12-20T20:59:30.000Z");

  // evt_r1 has a ready clip, evt_r2 is pending without a clip path.
  const auto interrupted = repo.mark_interrupted_clips("2026-12-20T22:00:01.000Z");
  ASSERT_TRUE(interrupted.ok()) << interrupted.error().describe();
  EXPECT_EQ(interrupted.value(), 1);
  const auto pending_after = repo.get("evt_r2");
  ASSERT_TRUE(pending_after.ok() && pending_after.value().has_value());
  EXPECT_EQ(pending_after.value()->clip_status, "failed");
  EXPECT_EQ(pending_after.value()->updated_at_utc, "2026-12-20T22:00:01.000Z");
  const auto ready_after = repo.get("evt_r1");
  ASSERT_TRUE(ready_after.ok() && ready_after.value().has_value());
  EXPECT_EQ(ready_after.value()->clip_status, "ready");
}

TEST(EventRepoTest, ListsClipsForPurgeAndEvidenceBeforeCutoff) {
  TempDbPath db_path("events_purge_queries");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  EventRecord low = make_event("evt_low", "cam1", "2026-12-10T10:00:00.000Z");
  low.severity = "low";
  EventRecord critical = make_event("evt_crit", "cam1", "2026-12-01T10:00:00.000Z");
  critical.severity = "critical";
  EventRecord high = make_event("evt_high", "cam1", "2026-12-05T10:00:00.000Z");
  high.severity = "high";
  EventRecord no_clip = make_event("evt_noclip", "cam1", "2026-12-02T10:00:00.000Z");
  ASSERT_TRUE(repo.insert(low).ok());
  ASSERT_TRUE(repo.insert(critical).ok());
  ASSERT_TRUE(repo.insert(high).ok());
  ASSERT_TRUE(repo.insert(no_clip).ok());
  ASSERT_TRUE(repo.set_clip_result("evt_low", "ready", "clips/2026/12/10/evt_low.mp4", "t").ok());
  ASSERT_TRUE(
      repo.set_clip_result("evt_crit", "ready", "clips/2026/12/01/evt_crit.mp4", "t").ok());
  ASSERT_TRUE(repo.set_clip_result("evt_high", "ready", "clips/2026/12/05/evt_high.mp4", "t").ok());
  ASSERT_TRUE(repo.set_snapshot_path("evt_noclip", "snapshots/2026/12/02/evt_noclip.jpg", "t").ok());

  const auto with_clips = repo.list_events_with_clip();
  ASSERT_TRUE(with_clips.ok()) << with_clips.error().describe();
  ASSERT_EQ(with_clips.value().size(), 3U);
  EXPECT_EQ(with_clips.value()[0].id, "evt_low");
  EXPECT_EQ(with_clips.value()[1].id, "evt_high");
  EXPECT_EQ(with_clips.value()[2].id, "evt_crit");

  const auto before = repo.list_with_evidence_before("2026-12-06T00:00:00.000Z");
  ASSERT_TRUE(before.ok()) << before.error().describe();
  ASSERT_EQ(before.value().size(), 3U);
  EXPECT_EQ(before.value()[0].id, "evt_crit");
  EXPECT_EQ(before.value()[1].id, "evt_noclip");
  EXPECT_EQ(before.value()[2].id, "evt_high");

  const auto empty_before = repo.list_with_evidence_before("2026-12-01T00:00:00.000Z");
  ASSERT_TRUE(empty_before.ok());
  EXPECT_TRUE(empty_before.value().empty());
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
  EXPECT_EQ(repo.set_snapshot_path("evt_x", "snapshots/x.jpg", "t").error().code,
            ErrorCode::db_error);
  EXPECT_EQ(repo.set_clip_result("evt_x", "ready", std::nullopt, "t").error().code,
            ErrorCode::db_error);
  EXPECT_EQ(repo.clear_evidence_paths("evt_x", true, true, "t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.set_notified("evt_x", true, "t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.close_active_events("t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.mark_interrupted_clips("t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.list_events_with_clip().error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.list_with_evidence_before("t").error().code, ErrorCode::db_error);
}

TEST(EventRepoTest, RecordsFeedbackAndOperatorAcknowledgements) {
  TempDbPath db_path("events_feedback");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  ASSERT_TRUE(repo.insert(make_event("evt_fb", "cam1", "2026-06-20T22:00:00.000Z")).ok());

  ASSERT_TRUE(repo
                  .set_operator_status("evt_fb", "confirmed", "2026-06-20T22:01:00.000Z", "alice",
                                       "2026-06-20T22:01:00.000Z")
                  .ok());
  auto fetched = repo.get("evt_fb");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->operator_status, "confirmed");
  EXPECT_EQ(fetched.value()->acknowledged_at_utc, "2026-06-20T22:01:00.000Z");
  EXPECT_EQ(fetched.value()->acknowledged_by, "alice");
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-06-20T22:01:00.000Z");

  // Updating the verdict without ack arguments keeps the existing ack fields.
  ASSERT_TRUE(repo
                  .set_operator_status("evt_fb", "authorized", std::nullopt, std::nullopt,
                                       "2026-06-20T22:05:00.000Z")
                  .ok());
  fetched = repo.get("evt_fb");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->operator_status, "authorized");
  EXPECT_EQ(fetched.value()->acknowledged_by, "alice");
  EXPECT_EQ(fetched.value()->updated_at_utc, "2026-06-20T22:05:00.000Z");

  EXPECT_EQ(repo.set_operator_status("missing", "confirmed", std::nullopt, std::nullopt, "t")
                .error()
                .code,
            ErrorCode::not_found);
  EXPECT_EQ(repo.set_operator_status("evt_fb", "", std::nullopt, std::nullopt, "t")
                .error()
                .code,
            ErrorCode::invalid_argument);

  EventFeedbackRecord confirmed;
  confirmed.event_id = "evt_fb";
  confirmed.verdict = "confirmed";
  confirmed.note = "looks good";
  confirmed.actor = "alice";
  confirmed.created_at_utc = "2026-06-20T22:01:00.000Z";
  ASSERT_TRUE(repo.insert_feedback(confirmed).ok());
  EventFeedbackRecord authorized;
  authorized.event_id = "evt_fb";
  authorized.verdict = "authorized";
  authorized.actor = "alice";
  authorized.created_at_utc = "2026-06-20T22:05:00.000Z";
  ASSERT_TRUE(repo.insert_feedback(authorized).ok());

  const auto feedback = repo.list_feedback("evt_fb");
  ASSERT_TRUE(feedback.ok()) << feedback.error().describe();
  ASSERT_EQ(feedback.value().size(), 2U);
  EXPECT_EQ(feedback.value()[0].verdict, "confirmed");
  EXPECT_EQ(feedback.value()[0].note, "looks good");
  EXPECT_EQ(feedback.value()[1].verdict, "authorized");
  EXPECT_FALSE(feedback.value()[1].note.has_value());
  EXPECT_TRUE(repo.list_feedback("missing").value().empty());

  EventFeedbackRecord invalid = confirmed;
  invalid.verdict.clear();
  EXPECT_EQ(repo.insert_feedback(invalid).error().code, ErrorCode::invalid_argument);
  EventFeedbackRecord unknown = confirmed;
  unknown.event_id = "evt_missing";
  EXPECT_EQ(repo.insert_feedback(unknown).error().code, ErrorCode::db_error);
}

TEST(EventRepoTest, ListsFilteredEventsWithPaginationAndTimeWindow) {
  TempDbPath db_path("events_filter");
  Database db = open_migrated(db_path);
  EventRepo repo(db);

  EventRecord e1 = make_event("evt_1", "cam_a", "2026-06-20T22:00:00.000Z");
  e1.rule_id = "r1";
  e1.severity = "high";
  EventRecord e2 = make_event("evt_2", "cam_a", "2026-06-20T22:10:00.000Z");
  e2.rule_id = "r2";
  e2.severity = "medium";
  EventRecord e3 = make_event("evt_3", "cam_b", "2026-06-20T22:20:00.000Z");
  e3.rule_id = "r1";
  e3.severity = "low";
  EventRecord e4 = make_event("evt_4", "cam_a", "2026-06-20T22:30:00.000Z");
  e4.rule_id = "r1";
  e4.severity = "high";
  e4.zone_id = "zone_x";
  ASSERT_TRUE(repo.insert(e1).ok());
  ASSERT_TRUE(repo.insert(e2).ok());
  ASSERT_TRUE(repo.insert(e3).ok());
  ASSERT_TRUE(repo.insert(e4).ok());
  ASSERT_TRUE(repo.close("evt_3", "2026-06-20T22:25:00.000Z").ok());
  ASSERT_TRUE(repo.close("evt_4", "2026-06-20T22:35:00.000Z").ok());
  ASSERT_TRUE(repo.set_operator_status("evt_2", "confirmed", std::nullopt, std::nullopt, "t").ok());
  ASSERT_TRUE(repo.set_operator_status("evt_4", "false_positive", std::nullopt, std::nullopt, "t").ok());

  EventQuery query;
  query.camera_id = "cam_a";
  auto listed = repo.list_filtered(query);
  ASSERT_TRUE(listed.ok()) << listed.error().describe();
  ASSERT_EQ(listed.value().size(), 3U);
  EXPECT_EQ(listed.value()[0].id, "evt_4");
  EXPECT_EQ(listed.value()[1].id, "evt_2");
  EXPECT_EQ(listed.value()[2].id, "evt_1");
  EXPECT_EQ(repo.count_filtered(query).value(), 3);

  query.limit = 2;
  query.offset = 1;
  listed = repo.list_filtered(query);
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 2U);
  EXPECT_EQ(listed.value()[0].id, "evt_2");
  EXPECT_EQ(listed.value()[1].id, "evt_1");

  EventQuery high_active = query;
  high_active.limit = 50;
  high_active.offset = 0;
  high_active.severity = "high";
  high_active.event_state = "active";
  EXPECT_EQ(repo.count_filtered(high_active).value(), 1);
  EXPECT_EQ(repo.list_filtered(high_active).value()[0].id, "evt_1");

  EventQuery zone_query;
  zone_query.zone_id = "zone_x";
  EXPECT_EQ(repo.list_filtered(zone_query).value().size(), 1U);
  EventQuery unreviewed;
  unreviewed.operator_status = "unreviewed";
  EXPECT_EQ(repo.count_filtered(unreviewed).value(), 2);  // evt_1, evt_3

  EventQuery window;
  window.from_utc = "2026-06-20T22:05:00.000Z";
  window.to_utc = "2026-06-20T22:20:00.000Z";
  listed = repo.list_filtered(window);
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 2U);
  EXPECT_EQ(listed.value()[0].id, "evt_3");
  EXPECT_EQ(listed.value()[1].id, "evt_2");

  const auto between = repo.list_started_between("2026-06-20T22:00:00.000Z",
                                                 "2026-06-20T22:20:00.000Z");
  ASSERT_TRUE(between.ok());
  ASSERT_EQ(between.value().size(), 3U);
  EXPECT_EQ(between.value()[0].id, "evt_1");
  EXPECT_EQ(between.value()[2].id, "evt_3");
  EXPECT_EQ(repo.list_started_between("2026-06-20T22:00:00.000Z",
                                      "2026-06-20T22:20:00.000Z", 2)
                .value()
                .size(),
            2U);
}

TEST(EventRepoTest, ComputesDashboardStats) {
  TempDbPath db_path("events_stats");
  Database db = open_migrated(db_path);
  EventRepo repo(db);
  const auto add = [&](const std::string& id, const std::string& started, const std::string& rule,
                       const std::string& severity) {
    EventRecord event = make_event(id, "cam_a", started);
    event.rule_id = rule;
    event.severity = severity;
    ASSERT_TRUE(repo.insert(event).ok());
  };
  add("s1", "2026-01-04T10:00:00.000Z", "r1", "high");
  add("s2", "2026-01-04T11:00:00.000Z", "r2", "low");
  add("s3", "2026-01-09T09:00:00.000Z", "r1", "high");
  add("s4", "2026-01-10T12:00:00.000Z", "r1", "high");
  add("s_old", "2025-12-01T00:00:00.000Z", "r3", "medium");
  ASSERT_TRUE(repo.set_operator_status("s1", "confirmed", std::nullopt, std::nullopt, "t").ok());
  ASSERT_TRUE(repo.close("s3", "2026-01-09T09:05:00.000Z").ok());

  const auto stats = repo.stats(7, "2026-01-10T12:00:00.000Z");
  ASSERT_TRUE(stats.ok()) << stats.error().describe();
  EXPECT_EQ(stats.value().total, 5);
  EXPECT_EQ(stats.value().active, 4);
  EXPECT_EQ(stats.value().unreviewed, 4);
  EXPECT_EQ(stats.value().since_days, 7);
  EXPECT_EQ(stats.value().by_severity.at("high"), 3);
  EXPECT_EQ(stats.value().by_severity.at("low"), 1);
  EXPECT_EQ(stats.value().by_severity.at("medium"), 1);
  ASSERT_FALSE(stats.value().by_rule.empty());
  EXPECT_EQ(stats.value().by_rule[0].first, "r1");
  EXPECT_EQ(stats.value().by_rule[0].second, 3);
  ASSERT_EQ(stats.value().by_day.size(), 7U);
  EXPECT_EQ(stats.value().by_day.front().first, "2026-01-04");
  EXPECT_EQ(stats.value().by_day.front().second, 2);
  EXPECT_EQ(stats.value().by_day[1].second, 0);
  EXPECT_EQ(stats.value().by_day[5].first, "2026-01-09");
  EXPECT_EQ(stats.value().by_day[5].second, 1);
  EXPECT_EQ(stats.value().by_day.back().first, "2026-01-10");
  EXPECT_EQ(stats.value().by_day.back().second, 1);
  EXPECT_EQ(repo.stats(7, "not-a-timestamp").error().code, ErrorCode::parse_error);
}
