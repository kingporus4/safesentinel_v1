#include "store/migrations.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "core/time.hpp"
#include "store/sqlite.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::current_schema_version;
using sentinel::store::Database;
using sentinel::store::migrate;
using sentinel::store::Migration;
using sentinel::store::schema_migrations;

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

bool object_exists(const Database& db, std::string_view type, std::string_view name) {
  auto statement = db.prepare("SELECT COUNT(*) FROM sqlite_master WHERE type = ?1 AND name = ?2");
  if (!statement) {
    ADD_FAILURE() << statement.error().describe();
    return false;
  }
  statement.value().bind(1, type);
  statement.value().bind(2, name);
  bool row = false;
  const auto stepped = statement.value().step(row);
  if (!stepped || !row) {
    ADD_FAILURE() << "sqlite_master lookup failed for " << std::string(type) << " "
                  << std::string(name) << (stepped ? "" : ": " + stepped.error().describe());
    return false;
  }
  return statement.value().column_int64(0) == 1;
}

std::int64_t scalar_count(const Database& db, std::string_view sql) {
  auto statement = db.prepare(sql);
  if (!statement) {
    ADD_FAILURE() << statement.error().describe();
    return -1;
  }
  bool row = false;
  const auto stepped = statement.value().step(row);
  if (!stepped || !row) {
    ADD_FAILURE() << (stepped ? "query returned no rows" : stepped.error().describe());
    return -1;
  }
  return statement.value().column_int64(0);
}

std::string event_insert_sql(const std::string& id, const std::string& severity) {
  return "INSERT INTO events(id, camera_id, rule_id, rule_name, rule_type, severity, event_state, "
         "started_at_utc, created_at_utc, updated_at_utc) VALUES ('" +
         id + "', 'cam1', 'r1', 'Loitering', 'loitering', '" + severity +
         "', 'active', '2026-12-20T10:00:00.000Z', '2026-12-20T10:00:00.000Z', "
         "'2026-12-20T10:00:00.000Z')";
}

}  // namespace

TEST(MigrationsTest, AppliesLockedV1SchemaFromEmptyDatabase) {
  ASSERT_EQ(schema_migrations().size(), 2U);
  EXPECT_EQ(schema_migrations().front().version, 1);
  EXPECT_EQ(schema_migrations().front().name, "initial_schema_v1");
  EXPECT_EQ(schema_migrations().back().version, 2);
  EXPECT_EQ(schema_migrations().back().name, "baseline_meta_v2");

  TempDbPath db_file("migrate_v1");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database& db = opened.value();

  auto before = current_schema_version(db);
  ASSERT_TRUE(before.ok()) << before.error().describe();
  EXPECT_EQ(before.value(), 0);

  auto applied = migrate(db);
  ASSERT_TRUE(applied.ok()) << applied.error().describe();
  EXPECT_EQ(applied.value().from_version, 0);
  EXPECT_EQ(applied.value().to_version, 2);
  EXPECT_EQ(applied.value().applied_count, 2);

  auto after = current_schema_version(db);
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after.value(), 2);

  const char* tables[] = {
      "schema_migrations", "settings",       "config_history", "models",
      "cameras",           "events",         "event_feedback", "alerts",
      "stats_hourly",      "baseline_windows", "baseline_meta", "camera_health",
      "system_events",     "audit_log",      "sessions",       "users",
      "snapshot_index",
  };
  for (const char* table : tables) {
    SCOPED_TRACE(table);
    EXPECT_TRUE(object_exists(db, "table", table));
  }

  const char* indexes[] = {
      "idx_events_camera_time", "idx_events_status",   "idx_events_rule",
      "idx_alerts_due",         "idx_alerts_event",    "idx_baseline_windows_time",
      "idx_system_events_time", "idx_audit_time",
  };
  for (const char* index : indexes) {
    SCOPED_TRACE(index);
    EXPECT_TRUE(object_exists(db, "index", index));
  }
  EXPECT_EQ(scalar_count(db,
                         "SELECT COUNT(*) FROM sqlite_master "
                         "WHERE type = 'index' AND name NOT LIKE 'sqlite_autoindex%'"),
            8);

  auto rows = db.prepare(
      "SELECT version, applied_at_utc FROM schema_migrations ORDER BY version ASC");
  ASSERT_TRUE(rows.ok());
  for (std::int64_t expected_version = 1; expected_version <= 2; ++expected_version) {
    bool row = false;
    ASSERT_TRUE(rows.value().step(row).ok());
    ASSERT_TRUE(row);
    EXPECT_EQ(rows.value().column_int64(0), expected_version);
    const auto timestamp = sentinel::core::parse_utc_ms(rows.value().column_text(1));
    ASSERT_TRUE(timestamp.ok()) << timestamp.error().describe();
  }
  bool row = false;
  ASSERT_TRUE(rows.value().step(row).ok());
  EXPECT_FALSE(row);

  EXPECT_TRUE(db.quick_check().ok());
}

TEST(MigrationsTest, ReapplyingIsANoOp) {
  TempDbPath db_file("migrate_noop");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();
  ASSERT_TRUE(migrate(db).ok());

  auto second = migrate(db);
  ASSERT_TRUE(second.ok()) << second.error().describe();
  EXPECT_EQ(second.value().from_version, 2);
  EXPECT_EQ(second.value().to_version, 2);
  EXPECT_EQ(second.value().applied_count, 0);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM schema_migrations"), 2);
}

TEST(MigrationsTest, EnforcesCheckConstraintsForeignKeysAndCascade) {
  TempDbPath db_file("migrate_constraints");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();
  ASSERT_TRUE(migrate(db).ok());

  ASSERT_TRUE(db.exec(event_insert_sql("evt_ok", "high")).ok());

  const auto bad_severity = db.exec(event_insert_sql("evt_bad1", "urgent"));
  EXPECT_FALSE(bad_severity.ok());
  EXPECT_EQ(bad_severity.error().code, ErrorCode::db_error);

  const auto bad_operator = db.exec("UPDATE events SET operator_status = 'ignored' WHERE id = 'evt_ok'");
  EXPECT_FALSE(bad_operator.ok());
  EXPECT_EQ(bad_operator.error().code, ErrorCode::db_error);

  const auto bad_clip = db.exec("UPDATE events SET clip_status = 'encoding' WHERE id = 'evt_ok'");
  EXPECT_FALSE(bad_clip.ok());
  EXPECT_EQ(bad_clip.error().code, ErrorCode::db_error);

  const auto bad_fk = db.exec(
      "INSERT INTO event_feedback(event_id, verdict, actor, created_at_utc) "
      "VALUES ('evt_missing', 'confirmed', 'op', '2026-12-20T10:01:00.000Z')");
  EXPECT_FALSE(bad_fk.ok());
  EXPECT_EQ(bad_fk.error().code, ErrorCode::db_error);

  ASSERT_TRUE(db
                  .exec("INSERT INTO event_feedback(event_id, verdict, note, actor, created_at_utc) "
                        "VALUES ('evt_ok', 'confirmed', 'seen', 'operator', "
                        "'2026-12-20T10:01:00.000Z')")
                  .ok());
  ASSERT_TRUE(db
                  .exec("INSERT INTO alerts(event_id, channel_id, idempotency_key, created_at_utc, "
                        "updated_at_utc) VALUES ('evt_ok', 'telegram_main', "
                        "'evt_ok:telegram_main:alert', '2026-12-20T10:01:00.000Z', "
                        "'2026-12-20T10:01:00.000Z')")
                  .ok());
  const auto duplicate_alert = db.exec(
      "INSERT INTO alerts(event_id, channel_id, idempotency_key, created_at_utc, updated_at_utc) "
      "VALUES ('evt_ok', 'telegram_main', 'evt_ok:telegram_main:alert', "
      "'2026-12-20T10:01:00.000Z', '2026-12-20T10:01:00.000Z')");
  EXPECT_FALSE(duplicate_alert.ok());
  EXPECT_EQ(duplicate_alert.error().code, ErrorCode::db_error);

  ASSERT_TRUE(db
                  .exec("INSERT INTO snapshot_index(event_id, file_path, created_at_utc) "
                        "VALUES ('evt_ok', 'snapshots/2026/12/20/evt_ok.jpg', "
                        "'2026-12-20T10:01:00.000Z')")
                  .ok());
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM event_feedback"), 1);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM alerts"), 1);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM snapshot_index"), 1);

  ASSERT_TRUE(db.exec("DELETE FROM events WHERE id = 'evt_ok'").ok());
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM event_feedback"), 0);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM alerts"), 0);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM snapshot_index"), 0);
}

TEST(MigrationsTest, EventRowRoundTripsWithDefaults) {
  TempDbPath db_file("migrate_event_roundtrip");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();
  ASSERT_TRUE(migrate(db).ok());

  ASSERT_TRUE(db
                  .exec("INSERT INTO events(id, camera_id, zone_id, rule_id, rule_name, rule_type, "
                        "severity, event_state, score, reason, started_at_utc, started_at_local, "
                        "subjects_json, metrics_json, snapshot_path, clip_path, notified, "
                        "verification_json, model_id, config_version, created_at_utc, "
                        "updated_at_utc) VALUES ('evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C', 'cam_north_gate', "
                        "'zone_loiter_1', 'rule_loitering_01', 'After-hours loitering', "
                        "'loitering', 'high', 'active', 4.25, 'dwell 18.5s > threshold 12.0s', "
                        "'2026-12-20T21:14:03.212Z', '2026-12-21T02:44:03.212+05:30', "
                        "'[{\"class\":\"person\",\"track_id\":7}]', '{\"dwell_s\":18.5}', "
                        "'snapshots/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.jpg', "
                        "'clips/2026/12/21/evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C.mp4', 1, "
                        "'{\"state\":\"unverified\"}', 'dfine_nano_coco_v1', 14, "
                        "'2026-12-20T21:14:04.000Z', '2026-12-20T21:14:05.000Z')")
                  .ok());

  auto select = db.prepare(
      "SELECT camera_id, zone_id, severity, event_state, operator_status, acknowledged_at_utc, "
      "score, reason, started_at_utc, started_at_local, clip_status, notified, "
      "verification_json, model_id, config_version FROM events WHERE id = ?1");
  ASSERT_TRUE(select.ok());
  select.value().bind(1, "evt_01J9Z6Q3K8YV2D4R5T7M9X1B3C");
  bool row = false;
  ASSERT_TRUE(select.value().step(row).ok());
  ASSERT_TRUE(row);
  EXPECT_EQ(select.value().column_text(0), "cam_north_gate");
  EXPECT_EQ(select.value().column_text(1), "zone_loiter_1");
  EXPECT_EQ(select.value().column_text(2), "high");
  EXPECT_EQ(select.value().column_text(3), "active");
  EXPECT_EQ(select.value().column_text(4), "unreviewed");
  EXPECT_TRUE(select.value().column_is_null(5));
  EXPECT_DOUBLE_EQ(select.value().column_double(6), 4.25);
  EXPECT_EQ(select.value().column_text(7), "dwell 18.5s > threshold 12.0s");
  EXPECT_EQ(select.value().column_text(8), "2026-12-20T21:14:03.212Z");
  EXPECT_EQ(select.value().column_text(9), "2026-12-21T02:44:03.212+05:30");
  EXPECT_EQ(select.value().column_text(10), "pending");
  EXPECT_TRUE(select.value().column_bool(11));
  EXPECT_EQ(select.value().column_text(12), "{\"state\":\"unverified\"}");
  EXPECT_EQ(select.value().column_text(13), "dfine_nano_coco_v1");
  EXPECT_EQ(select.value().column_int64(14), 14);
}

TEST(MigrationsTest, RejectsDatabaseFromNewerBinary) {
  TempDbPath db_file("migrate_newer");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();
  ASSERT_TRUE(migrate(db).ok());
  ASSERT_TRUE(db
                  .exec("INSERT INTO schema_migrations(version, applied_at_utc) "
                        "VALUES (99, '2026-12-20T00:00:00.000Z')")
                  .ok());

  const auto result = migrate(db);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::db_error);
  EXPECT_NE(result.error().message.find("newer"), std::string::npos) << result.error().describe();
}

TEST(MigrationsTest, RejectsNonContiguousMigrationHistory) {
  TempDbPath db_file("migrate_history");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();
  ASSERT_TRUE(db
                  .exec("CREATE TABLE schema_migrations ("
                        "version INTEGER PRIMARY KEY, applied_at_utc TEXT NOT NULL); "
                        "INSERT INTO schema_migrations(version, applied_at_utc) "
                        "VALUES (2, '2026-12-20T00:00:00.000Z')")
                  .ok());

  const std::vector<Migration> migrations = {
      Migration{1, "a", "CREATE TABLE a(id INTEGER);"},
      Migration{2, "b", "CREATE TABLE b(id INTEGER);"},
  };
  const auto result = migrate(db, migrations);
  EXPECT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::db_error);
  EXPECT_NE(result.error().message.find("contiguous"), std::string::npos)
      << result.error().describe();
}

TEST(MigrationsTest, RollsBackFailedMigrationAndCanResume) {
  TempDbPath db_file("migrate_rollback");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();

  const std::vector<Migration> broken = {
      Migration{1, "create_a",
                "CREATE TABLE a(id INTEGER PRIMARY KEY); INSERT INTO a(id) VALUES (1);"},
      Migration{2, "broken",
                "CREATE TABLE b(id INTEGER PRIMARY KEY); "
                "INSERT INTO missing_table(x) VALUES (1);"},
  };
  const auto failed = migrate(db, broken);
  EXPECT_FALSE(failed.ok());
  EXPECT_EQ(failed.error().code, ErrorCode::db_error);
  EXPECT_NE(failed.error().describe().find("migration 2 (broken)"), std::string::npos)
      << failed.error().describe();
  EXPECT_TRUE(object_exists(db, "table", "a"));
  EXPECT_FALSE(object_exists(db, "table", "b"));
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM a"), 1);
  EXPECT_EQ(scalar_count(db, "SELECT COUNT(*) FROM schema_migrations"), 1);
  const auto version = current_schema_version(db);
  ASSERT_TRUE(version.ok());
  EXPECT_EQ(version.value(), 1);

  const std::vector<Migration> fixed = {
      Migration{1, "create_a",
                "CREATE TABLE a(id INTEGER PRIMARY KEY); INSERT INTO a(id) VALUES (1);"},
      Migration{2, "fixed_b", "CREATE TABLE b(id INTEGER PRIMARY KEY);"},
  };
  const auto resumed = migrate(db, fixed);
  ASSERT_TRUE(resumed.ok()) << resumed.error().describe();
  EXPECT_EQ(resumed.value().from_version, 1);
  EXPECT_EQ(resumed.value().to_version, 2);
  EXPECT_EQ(resumed.value().applied_count, 1);
  EXPECT_TRUE(object_exists(db, "table", "b"));
  const auto final_version = current_schema_version(db);
  ASSERT_TRUE(final_version.ok());
  EXPECT_EQ(final_version.value(), 2);
}

TEST(MigrationsTest, ValidatesMigrationDefinitionsBeforeTouchingDatabase) {
  TempDbPath db_file("migrate_validate");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();

  const std::vector<Migration> missing_one = {Migration{2, "skip_one", "CREATE TABLE x(id INTEGER);"}};
  const auto r1 = migrate(db, missing_one);
  EXPECT_FALSE(r1.ok());
  EXPECT_EQ(r1.error().code, ErrorCode::invalid_argument);

  const std::vector<Migration> empty_sql = {Migration{1, "empty", ""}};
  const auto r2 = migrate(db, empty_sql);
  EXPECT_FALSE(r2.ok());
  EXPECT_EQ(r2.error().code, ErrorCode::invalid_argument);

  const std::vector<Migration> gap = {
      Migration{1, "a", "CREATE TABLE a(id INTEGER);"},
      Migration{3, "c", "CREATE TABLE c(id INTEGER);"},
  };
  const auto r3 = migrate(db, gap);
  EXPECT_FALSE(r3.ok());
  EXPECT_EQ(r3.error().code, ErrorCode::invalid_argument);

  EXPECT_FALSE(object_exists(db, "table", "schema_migrations"));
  const auto version = current_schema_version(db);
  ASSERT_TRUE(version.ok());
  EXPECT_EQ(version.value(), 0);
}

TEST(MigrationsTest, EmptyMigrationListIsANoOp) {
  TempDbPath db_file("migrate_empty");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();

  const auto result = migrate(db, {});
  ASSERT_TRUE(result.ok()) << result.error().describe();
  EXPECT_EQ(result.value().from_version, 0);
  EXPECT_EQ(result.value().to_version, 0);
  EXPECT_EQ(result.value().applied_count, 0);
  const auto version = current_schema_version(db);
  ASSERT_TRUE(version.ok());
  EXPECT_EQ(version.value(), 0);
}
