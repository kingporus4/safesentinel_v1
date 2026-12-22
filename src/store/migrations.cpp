#include "store/migrations.hpp"

#include <string>

#include "core/time.hpp"

namespace sentinel::store {
namespace {

// Locked v1 schema from SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4.
// Connection pragmas (WAL, foreign_keys, ...) are applied by Database::open;
// `schema_migrations` is created and maintained by the migration runner.
constexpr std::string_view kInitialSchemaV1Sql = R"SQL(
CREATE TABLE settings (
  key TEXT PRIMARY KEY,
  value_json TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE config_history (
  version INTEGER PRIMARY KEY,
  applied_at_utc TEXT NOT NULL,
  actor TEXT NOT NULL,
  source TEXT NOT NULL,          -- file | ui | rollback
  config_json TEXT NOT NULL,     -- redacted effective config
  note TEXT
);

CREATE TABLE models (
  id TEXT PRIMARY KEY,
  family TEXT NOT NULL,
  path TEXT NOT NULL,
  sha256 TEXT NOT NULL,
  license TEXT NOT NULL,
  input_size_json TEXT NOT NULL,
  class_map_json TEXT NOT NULL,
  registered_at_utc TEXT NOT NULL,
  active INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE cameras (
  id TEXT PRIMARY KEY,
  name TEXT NOT NULL,
  enabled INTEGER NOT NULL DEFAULT 1,
  config_hash TEXT NOT NULL,
  config_version INTEGER NOT NULL,
  created_at_utc TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE events (
  id TEXT PRIMARY KEY,
  camera_id TEXT NOT NULL,
  zone_id TEXT,
  rule_id TEXT NOT NULL,
  rule_name TEXT NOT NULL,
  rule_type TEXT NOT NULL,
  severity TEXT NOT NULL CHECK (severity IN ('low','medium','high','critical')),
  event_state TEXT NOT NULL CHECK (event_state IN ('active','closed')),
  operator_status TEXT NOT NULL DEFAULT 'unreviewed'
    CHECK (operator_status IN ('unreviewed','confirmed','false_positive','authorized','uncertain')),
  acknowledged_at_utc TEXT,
  acknowledged_by TEXT,
  score REAL,
  reason TEXT,
  started_at_utc TEXT NOT NULL,
  closed_at_utc TEXT,
  started_at_local TEXT,
  subjects_json TEXT,
  metrics_json TEXT,
  snapshot_path TEXT,
  clip_path TEXT,
  clip_status TEXT NOT NULL DEFAULT 'pending'
    CHECK (clip_status IN ('pending','ready','failed','skipped_disk_pressure','disabled')),
  notified INTEGER NOT NULL DEFAULT 0,
  verification_json TEXT,
  model_id TEXT,
  config_version INTEGER,
  created_at_utc TEXT NOT NULL,
  updated_at_utc TEXT NOT NULL
);
CREATE INDEX idx_events_camera_time ON events(camera_id, started_at_utc DESC);
CREATE INDEX idx_events_status ON events(event_state, operator_status);
CREATE INDEX idx_events_rule ON events(rule_id, started_at_utc DESC);

CREATE TABLE event_feedback (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id TEXT NOT NULL REFERENCES events(id) ON DELETE CASCADE,
  verdict TEXT NOT NULL CHECK (verdict IN ('confirmed','false_positive','authorized','uncertain')),
  note TEXT,
  actor TEXT NOT NULL,
  created_at_utc TEXT NOT NULL
);

CREATE TABLE alerts (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  event_id TEXT NOT NULL REFERENCES events(id) ON DELETE CASCADE,
  channel_id TEXT NOT NULL,
  purpose TEXT NOT NULL DEFAULT 'alert',  -- alert | clip_ready | event_closed
  idempotency_key TEXT NOT NULL UNIQUE,
  destination TEXT,
  payload_summary TEXT,
  status TEXT NOT NULL DEFAULT 'pending'
    CHECK (status IN ('pending','sent','failed_retryable','failed_permanent','suppressed','cancelled')),
  attempts INTEGER NOT NULL DEFAULT 0,
  max_attempts INTEGER NOT NULL DEFAULT 8,
  next_attempt_at_utc TEXT,
  last_error TEXT,
  http_status INTEGER,
  created_at_utc TEXT NOT NULL,
  sent_at_utc TEXT,
  updated_at_utc TEXT NOT NULL
);
CREATE INDEX idx_alerts_due ON alerts(status, next_attempt_at_utc);
CREATE INDEX idx_alerts_event ON alerts(event_id);

CREATE TABLE stats_hourly (
  camera_id TEXT NOT NULL,
  zone_id TEXT NOT NULL,
  class_name TEXT NOT NULL,
  dow_local INTEGER NOT NULL,       -- 0=Mon .. 6=Sun
  hour_local INTEGER NOT NULL,      -- 0..23
  zone_hash TEXT NOT NULL,
  n INTEGER NOT NULL DEFAULT 0,
  count_mean REAL, count_m2 REAL,
  dwell_mean REAL, dwell_m2 REAL,
  speed_mean REAL, speed_m2 REAL,
  updated_at_utc TEXT NOT NULL,
  PRIMARY KEY (camera_id, zone_id, class_name, dow_local, hour_local, zone_hash)
);

CREATE TABLE baseline_windows (
  camera_id TEXT NOT NULL,
  zone_id TEXT NOT NULL,
  class_name TEXT NOT NULL,
  window_start_utc TEXT NOT NULL,
  object_count INTEGER NOT NULL,
  max_dwell REAL,
  mean_speed REAL,
  PRIMARY KEY (camera_id, zone_id, class_name, window_start_utc)
);
CREATE INDEX idx_baseline_windows_time ON baseline_windows(window_start_utc);

CREATE TABLE camera_health (
  camera_id TEXT PRIMARY KEY,
  state TEXT NOT NULL,
  last_frame_utc TEXT,
  last_frame_mono_ms INTEGER,
  actual_analysis_fps REAL,
  reconnects INTEGER NOT NULL DEFAULT 0,
  last_error TEXT,
  updated_at_utc TEXT NOT NULL
);

CREATE TABLE system_events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts_utc TEXT NOT NULL,
  level TEXT NOT NULL,
  component TEXT NOT NULL,
  code TEXT NOT NULL,
  message TEXT NOT NULL,
  detail_json TEXT
);
CREATE INDEX idx_system_events_time ON system_events(ts_utc DESC);

CREATE TABLE audit_log (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts_utc TEXT NOT NULL,
  actor TEXT NOT NULL,
  action TEXT NOT NULL,
  detail_json TEXT,
  remote_addr TEXT
);
CREATE INDEX idx_audit_time ON audit_log(ts_utc DESC);

CREATE TABLE sessions (
  token_hash TEXT PRIMARY KEY,
  user_id INTEGER NOT NULL,
  created_at_utc TEXT NOT NULL,
  expires_at_utc TEXT NOT NULL,
  last_seen_at_utc TEXT NOT NULL,
  revoked INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE users (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  username TEXT NOT NULL UNIQUE,
  password_hash TEXT NOT NULL,
  role TEXT NOT NULL CHECK (role IN ('admin','operator','viewer')),
  created_at_utc TEXT NOT NULL,
  last_login_at_utc TEXT
);

CREATE TABLE snapshot_index (
  event_id TEXT PRIMARY KEY REFERENCES events(id) ON DELETE CASCADE,
  file_path TEXT NOT NULL,
  created_at_utc TEXT NOT NULL
);
)SQL";

// Phase 6: per (camera, zone, class, zone_hash) baseline metadata used for
// warm-up tracking and daily EWMA drift adaptation (Section 6.9 / 8.9).
constexpr std::string_view kBaselineMetaV2Sql = R"SQL(
CREATE TABLE baseline_meta (
  camera_id TEXT NOT NULL,
  zone_id TEXT NOT NULL,
  class_name TEXT NOT NULL,
  zone_hash TEXT NOT NULL,
  first_seen_utc TEXT NOT NULL,
  last_drift_date TEXT,
  PRIMARY KEY (camera_id, zone_id, class_name, zone_hash)
);
)SQL";

Status validate_migrations(const std::vector<Migration>& migrations) {
  for (std::size_t i = 0; i < migrations.size(); ++i) {
    const Migration& migration = migrations[i];
    const int expected = static_cast<int>(i) + 1;
    if (migration.version != expected) {
      return Status::error(ErrorCode::invalid_argument,
                           "migration versions must be consecutive starting at 1 (expected " +
                               std::to_string(expected) + ", got " +
                               std::to_string(migration.version) + ")",
                           "migrate");
    }
    if (migration.sql.empty()) {
      return Status::error(ErrorCode::invalid_argument, "migration SQL must not be empty",
                           "migration " + std::to_string(migration.version));
    }
  }
  return Status::success();
}

Result<std::vector<int>> read_applied_versions(const Database& db) {
  std::vector<int> versions;
  Result<Statement> statement =
      db.prepare("SELECT version FROM schema_migrations ORDER BY version ASC");
  if (!statement) {
    return statement.error();
  }
  bool has_row = false;
  while (true) {
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    versions.push_back(static_cast<int>(statement.value().column_int64(0)));
  }
  return versions;
}

Result<MigrationResult> fail_migration(const Status& failure, const Migration& migration) {
  return Error{failure.error().code, failure.error().message,
               "migration " + std::to_string(migration.version) + " (" +
                   std::string(migration.name) + ")"};
}

}  // namespace

const std::vector<Migration>& schema_migrations() {
  static const std::vector<Migration> migrations = {
      Migration{1, "initial_schema_v1", kInitialSchemaV1Sql},
      Migration{2, "baseline_meta_v2", kBaselineMetaV2Sql},
  };
  return migrations;
}

Result<int> current_schema_version(const Database& db) {
  if (!db.is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "current_schema_version"};
  }
  {
    Result<Statement> exists = db.prepare(
        "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'schema_migrations'");
    if (!exists) {
      return exists.error();
    }
    bool has_row = false;
    Status stepped = exists.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      return 0;
    }
  }
  Result<Statement> statement = db.prepare("SELECT COALESCE(MAX(version), 0) FROM schema_migrations");
  if (!statement) {
    return statement.error();
  }
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return 0;
  }
  return static_cast<int>(statement.value().column_int64(0));
}

Result<MigrationResult> migrate(Database& db, const std::vector<Migration>& migrations) {
  if (!db.is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "migrate"};
  }
  Status valid = validate_migrations(migrations);
  if (!valid) {
    return valid.error();
  }

  Status ensure_table = db.exec(
      "CREATE TABLE IF NOT EXISTS schema_migrations ("
      "version INTEGER PRIMARY KEY, applied_at_utc TEXT NOT NULL)");
  if (!ensure_table) {
    return ensure_table.error();
  }

  Result<std::vector<int>> applied = read_applied_versions(db);
  if (!applied) {
    return applied.error();
  }
  const std::vector<int>& applied_versions = applied.value();
  for (std::size_t i = 0; i < applied_versions.size(); ++i) {
    const int expected = static_cast<int>(i) + 1;
    if (applied_versions[i] == expected) {
      continue;
    }
    if (applied_versions[i] > expected &&
        static_cast<std::size_t>(applied_versions[i]) > migrations.size()) {
      return Error{ErrorCode::db_error,
                   "database schema version " + std::to_string(applied_versions[i]) +
                       " is newer than this binary supports (" +
                       std::to_string(migrations.size()) + ")",
                   "migrate"};
    }
    return Error{ErrorCode::db_error,
                 "schema_migrations is not a contiguous sequence starting at 1 (found version " +
                     std::to_string(applied_versions[i]) + " where " + std::to_string(expected) +
                     " was expected)",
                 "migrate"};
  }

  MigrationResult result;
  result.from_version =
      applied_versions.empty() ? 0 : applied_versions.back();
  result.to_version = migrations.empty() ? 0 : migrations.back().version;

  for (std::size_t i = applied_versions.size(); i < migrations.size(); ++i) {
    const Migration& migration = migrations[i];

    Status begin = db.exec("BEGIN IMMEDIATE");
    if (!begin) {
      return fail_migration(begin, migration);
    }

    Status apply = db.exec(migration.sql);
    if (!apply) {
      (void)db.exec("ROLLBACK");
      return fail_migration(apply, migration);
    }

    Result<Statement> insert = db.prepare(
        "INSERT INTO schema_migrations(version, applied_at_utc) VALUES (?1, ?2)");
    if (!insert) {
      (void)db.exec("ROLLBACK");
      return fail_migration(Status::error(insert.error().code, insert.error().message), migration);
    }
    insert.value().bind(1, static_cast<std::int64_t>(migration.version));
    insert.value().bind(2, core::format_utc_ms(core::utc_now_ms()));
    bool has_row = false;
    Status inserted = insert.value().step(has_row);
    if (!inserted) {
      (void)db.exec("ROLLBACK");
      return fail_migration(inserted, migration);
    }

    Status commit = db.exec("COMMIT");
    if (!commit) {
      (void)db.exec("ROLLBACK");
      return fail_migration(commit, migration);
    }
    ++result.applied_count;
  }

  Result<Statement> fk_check = db.prepare("PRAGMA foreign_key_check");
  if (!fk_check) {
    return fk_check.error();
  }
  bool violation = false;
  Status checked = fk_check.value().step(violation);
  if (!checked) {
    return checked.error();
  }
  if (violation) {
    return Error{ErrorCode::db_error, "foreign key violations detected after migration",
                 "migrate"};
  }

  return result;
}

}  // namespace sentinel::store
