#include "baseline/baseline_repo.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace sentinel::baseline {
namespace {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

constexpr const char* kStatsColumns =
    "camera_id, zone_id, class_name, dow_local, hour_local, zone_hash, n, "
    "count_mean, count_m2, dwell_mean, dwell_m2, speed_mean, speed_m2, updated_at_utc";

Status db_error(std::string message) {
  return Status::error(ErrorCode::db_error, std::move(message), "baseline_repo");
}

Error db_result_error(std::string message) {
  return Error{ErrorCode::db_error, std::move(message), "baseline_repo"};
}

Status not_open() { return db_error("database connection is not open"); }

double read_number(const store::Statement& statement, int column) {
  if (statement.column_is_null(column)) {
    return 0.0;
  }
  return statement.column_double(column);
}

BaselineStatsRow read_stats(const store::Statement& statement) {
  BaselineStatsRow row;
  row.key.camera_id = statement.column_text(0);
  row.key.zone_id = statement.column_text(1);
  row.key.class_name = statement.column_text(2);
  row.key.dow_local = static_cast<int>(statement.column_int64(3));
  row.key.hour_local = static_cast<int>(statement.column_int64(4));
  row.key.zone_hash = statement.column_text(5);
  row.n = static_cast<std::uint64_t>(statement.column_int64(6));
  row.count_mean = read_number(statement, 7);
  row.count_m2 = read_number(statement, 8);
  row.dwell_mean = read_number(statement, 9);
  row.dwell_m2 = read_number(statement, 10);
  row.speed_mean = read_number(statement, 11);
  row.speed_m2 = read_number(statement, 12);
  row.updated_at_utc = statement.column_text(13);
  return row;
}

BaselineMetaRow read_meta(const store::Statement& statement) {
  BaselineMetaRow row;
  row.camera_id = statement.column_text(0);
  row.zone_id = statement.column_text(1);
  row.class_name = statement.column_text(2);
  row.zone_hash = statement.column_text(3);
  row.first_seen_utc = statement.column_text(4);
  if (!statement.column_is_null(5)) {
    row.last_drift_date = statement.column_text(5);
  }
  return row;
}

BaselineWindowRow read_window(const store::Statement& statement) {
  BaselineWindowRow row;
  row.camera_id = statement.column_text(0);
  row.zone_id = statement.column_text(1);
  row.class_name = statement.column_text(2);
  row.window_start_utc = statement.column_text(3);
  row.object_count = static_cast<int>(statement.column_int64(4));
  row.max_dwell = read_number(statement, 5);
  row.mean_speed = read_number(statement, 6);
  return row;
}

Status prepare_bind_error(const Error& error) {
  return Status::error(error.code, error.message, error.context);
}

Status bind_stats(store::Statement& statement, const BaselineStatsRow& row) {
  statement.bind(1, row.key.camera_id);
  statement.bind(2, row.key.zone_id);
  statement.bind(3, row.key.class_name);
  statement.bind(4, static_cast<std::int64_t>(row.key.dow_local));
  statement.bind(5, static_cast<std::int64_t>(row.key.hour_local));
  statement.bind(6, row.key.zone_hash);
  statement.bind(7, static_cast<std::int64_t>(row.n));
  statement.bind(8, row.count_mean);
  statement.bind(9, row.count_m2);
  statement.bind(10, row.dwell_mean);
  statement.bind(11, row.dwell_m2);
  statement.bind(12, row.speed_mean);
  statement.bind(13, row.speed_m2);
  statement.bind(14, row.updated_at_utc);
  return Status::success();
}

constexpr const char* kUpsertStatsSql =
    "INSERT INTO stats_hourly(camera_id, zone_id, class_name, dow_local, hour_local, zone_hash, "
    "n, count_mean, count_m2, dwell_mean, dwell_m2, speed_mean, speed_m2, updated_at_utc) "
    "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14) "
    "ON CONFLICT(camera_id, zone_id, class_name, dow_local, hour_local, zone_hash) DO UPDATE SET "
    "n = excluded.n, count_mean = excluded.count_mean, count_m2 = excluded.count_m2, "
    "dwell_mean = excluded.dwell_mean, dwell_m2 = excluded.dwell_m2, "
    "speed_mean = excluded.speed_mean, speed_m2 = excluded.speed_m2, "
    "updated_at_utc = excluded.updated_at_utc";

Status upsert_stats_with(store::Database& db, const BaselineStatsRow& row) {
  Result<store::Statement> statement = db.prepare(kUpsertStatsSql);
  if (!statement) {
    return prepare_bind_error(statement.error());
  }
  const Status bound = bind_stats(statement.value(), row);
  if (!bound) {
    return bound;
  }
  bool has_row = false;
  return statement.value().step(has_row);
}

Status run_transaction(store::Database& db,
                       const std::function<Status()>& body) {
  const Status begun = db.exec("BEGIN IMMEDIATE");
  if (!begun) {
    return begun;
  }
  const Status result = body();
  if (!result) {
    (void)db.exec("ROLLBACK");
    return result;
  }
  const Status committed = db.exec("COMMIT");
  if (!committed) {
    (void)db.exec("ROLLBACK");
    return committed;
  }
  return Status::success();
}

Result<int> delete_with_params(store::Database& db, std::string_view sql,
                               const std::vector<std::string_view>& params) {
  Result<store::Statement> statement = db.prepare(sql);
  if (!statement) {
    return statement.error();
  }
  for (std::size_t i = 0; i < params.size(); ++i) {
    statement.value().bind(static_cast<int>(i) + 1, params[i]);
  }
  bool has_row = false;
  const Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  return db.changes();
}

}  // namespace

Result<std::optional<BaselineStatsRow>> BaselineRepo::get_stats(
    const BaselineBucketKey& key) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      std::string("SELECT ") + kStatsColumns +
      " FROM stats_hourly WHERE camera_id = ?1 AND zone_id = ?2 AND class_name = ?3 "
      "AND dow_local = ?4 AND hour_local = ?5 AND zone_hash = ?6");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, key.camera_id);
  stmt.bind(2, key.zone_id);
  stmt.bind(3, key.class_name);
  stmt.bind(4, static_cast<std::int64_t>(key.dow_local));
  stmt.bind(5, static_cast<std::int64_t>(key.hour_local));
  stmt.bind(6, key.zone_hash);
  bool has_row = false;
  const Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<BaselineStatsRow>{};
  }
  return std::optional<BaselineStatsRow>{read_stats(stmt)};
}

Status BaselineRepo::upsert_stats(const BaselineStatsRow& row) const {
  if (!db_->is_open()) {
    return not_open();
  }
  return upsert_stats_with(*db_, row);
}

Status BaselineRepo::upsert_stats_batch(const std::vector<BaselineStatsRow>& rows) const {
  if (!db_->is_open()) {
    return not_open();
  }
  if (rows.empty()) {
    return Status::success();
  }
  return run_transaction(*db_, [this, &rows]() {
    for (const BaselineStatsRow& row : rows) {
      const Status status = upsert_stats_with(*db_, row);
      if (!status) {
        return status;
      }
    }
    return Status::success();
  });
}

Result<std::vector<BaselineStatsRow>> BaselineRepo::list_stats(
    std::string_view camera_id, std::string_view zone_id, std::string_view class_name,
    std::string_view zone_hash) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      std::string("SELECT ") + kStatsColumns +
      " FROM stats_hourly WHERE camera_id = ?1 AND zone_id = ?2 AND class_name = ?3 "
      "AND zone_hash = ?4 ORDER BY dow_local ASC, hour_local ASC");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, camera_id);
  stmt.bind(2, zone_id);
  stmt.bind(3, class_name);
  stmt.bind(4, zone_hash);
  std::vector<BaselineStatsRow> rows;
  for (;;) {
    bool has_row = false;
    const Status stepped = stmt.step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    rows.push_back(read_stats(stmt));
  }
  return rows;
}

Result<std::vector<BaselineStatsRow>> BaselineRepo::list_all_stats() const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      std::string("SELECT ") + kStatsColumns +
      " FROM stats_hourly ORDER BY camera_id, zone_id, class_name, zone_hash, dow_local, "
      "hour_local");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  std::vector<BaselineStatsRow> rows;
  for (;;) {
    bool has_row = false;
    const Status stepped = stmt.step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    rows.push_back(read_stats(stmt));
  }
  return rows;
}

Result<std::optional<BaselineMetaRow>> BaselineRepo::get_meta(
    std::string_view camera_id, std::string_view zone_id, std::string_view class_name,
    std::string_view zone_hash) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      "SELECT camera_id, zone_id, class_name, zone_hash, first_seen_utc, last_drift_date "
      "FROM baseline_meta WHERE camera_id = ?1 AND zone_id = ?2 AND class_name = ?3 "
      "AND zone_hash = ?4");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, camera_id);
  stmt.bind(2, zone_id);
  stmt.bind(3, class_name);
  stmt.bind(4, zone_hash);
  bool has_row = false;
  const Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<BaselineMetaRow>{};
  }
  return std::optional<BaselineMetaRow>{read_meta(stmt)};
}

Status BaselineRepo::upsert_meta(const BaselineMetaRow& row) const {
  if (!db_->is_open()) {
    return not_open();
  }
  Result<store::Statement> statement = db_->prepare(
      "INSERT INTO baseline_meta(camera_id, zone_id, class_name, zone_hash, first_seen_utc, "
      "last_drift_date) VALUES (?1, ?2, ?3, ?4, ?5, ?6) "
      "ON CONFLICT(camera_id, zone_id, class_name, zone_hash) DO UPDATE SET "
      "first_seen_utc = excluded.first_seen_utc, last_drift_date = excluded.last_drift_date");
  if (!statement) {
    return prepare_bind_error(statement.error());
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, row.camera_id);
  stmt.bind(2, row.zone_id);
  stmt.bind(3, row.class_name);
  stmt.bind(4, row.zone_hash);
  stmt.bind(5, row.first_seen_utc);
  if (row.last_drift_date.has_value() && !row.last_drift_date->empty()) {
    stmt.bind(6, *row.last_drift_date);
  } else {
    stmt.bind_null(6);
  }
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::vector<BaselineMetaRow>> BaselineRepo::list_meta() const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      "SELECT camera_id, zone_id, class_name, zone_hash, first_seen_utc, last_drift_date "
      "FROM baseline_meta ORDER BY camera_id, zone_id, class_name, zone_hash");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  std::vector<BaselineMetaRow> rows;
  for (;;) {
    bool has_row = false;
    const Status stepped = stmt.step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    rows.push_back(read_meta(stmt));
  }
  return rows;
}

Status BaselineRepo::insert_window(const BaselineWindowRow& row) const {
  if (!db_->is_open()) {
    return not_open();
  }
  Result<store::Statement> statement = db_->prepare(
      "INSERT INTO baseline_windows(camera_id, zone_id, class_name, window_start_utc, "
      "object_count, max_dwell, mean_speed) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) "
      "ON CONFLICT(camera_id, zone_id, class_name, window_start_utc) DO UPDATE SET "
      "object_count = excluded.object_count, max_dwell = excluded.max_dwell, "
      "mean_speed = excluded.mean_speed");
  if (!statement) {
    return prepare_bind_error(statement.error());
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, row.camera_id);
  stmt.bind(2, row.zone_id);
  stmt.bind(3, row.class_name);
  stmt.bind(4, row.window_start_utc);
  stmt.bind(5, static_cast<std::int64_t>(row.object_count));
  stmt.bind(6, row.max_dwell);
  stmt.bind(7, row.mean_speed);
  bool has_row = false;
  return stmt.step(has_row);
}

Status BaselineRepo::insert_windows(const std::vector<BaselineWindowRow>& rows) const {
  if (!db_->is_open()) {
    return not_open();
  }
  if (rows.empty()) {
    return Status::success();
  }
  return run_transaction(*db_, [this, &rows]() {
    for (const BaselineWindowRow& row : rows) {
      const Status status = insert_window(row);
      if (!status) {
        return status;
      }
    }
    return Status::success();
  });
}

Result<std::vector<BaselineWindowRow>> BaselineRepo::list_windows(
    std::string_view camera_id, std::string_view zone_id, std::string_view class_name,
    std::string_view from_utc_inclusive, std::string_view to_utc_exclusive) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  Result<store::Statement> statement = db_->prepare(
      "SELECT camera_id, zone_id, class_name, window_start_utc, object_count, max_dwell, "
      "mean_speed FROM baseline_windows WHERE camera_id = ?1 AND zone_id = ?2 "
      "AND class_name = ?3 AND window_start_utc >= ?4 AND window_start_utc < ?5 "
      "ORDER BY window_start_utc ASC");
  if (!statement) {
    return statement.error();
  }
  store::Statement& stmt = statement.value();
  stmt.bind(1, camera_id);
  stmt.bind(2, zone_id);
  stmt.bind(3, class_name);
  stmt.bind(4, from_utc_inclusive);
  stmt.bind(5, to_utc_exclusive);
  std::vector<BaselineWindowRow> rows;
  for (;;) {
    bool has_row = false;
    const Status stepped = stmt.step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    rows.push_back(read_window(stmt));
  }
  return rows;
}

Result<int> BaselineRepo::prune_windows_before(std::string_view utc) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  return delete_with_params(*db_, "DELETE FROM baseline_windows WHERE window_start_utc < ?1",
                            {utc});
}

Result<int> BaselineRepo::prune_stats_before(std::string_view utc) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  return delete_with_params(*db_, "DELETE FROM stats_hourly WHERE updated_at_utc < ?1", {utc});
}

Status BaselineRepo::delete_other_hashes(std::string_view camera_id,
                                         std::string_view zone_id,
                                         std::string_view class_name,
                                         std::string_view zone_hash) const {
  if (!db_->is_open()) {
    return not_open();
  }
  return run_transaction(*db_, [&]() {
    const auto stats_deleted = delete_with_params(
        *db_,
        "DELETE FROM stats_hourly WHERE camera_id = ?1 AND zone_id = ?2 AND class_name = ?3 "
        "AND zone_hash <> ?4",
        {camera_id, zone_id, class_name, zone_hash});
    if (!stats_deleted) {
      return Status::error(stats_deleted.error().code, stats_deleted.error().message,
                           stats_deleted.error().context);
    }
    const auto meta_deleted = delete_with_params(
        *db_,
        "DELETE FROM baseline_meta WHERE camera_id = ?1 AND zone_id = ?2 AND class_name = ?3 "
        "AND zone_hash <> ?4",
        {camera_id, zone_id, class_name, zone_hash});
    if (!meta_deleted) {
      return Status::error(meta_deleted.error().code, meta_deleted.error().message,
                           meta_deleted.error().context);
    }
    if (stats_deleted.value() > 0 || meta_deleted.value() > 0) {
      const auto windows_deleted = delete_with_params(
          *db_,
          "DELETE FROM baseline_windows WHERE camera_id = ?1 AND zone_id = ?2 "
          "AND class_name = ?3",
          {camera_id, zone_id, class_name});
      if (!windows_deleted) {
        return Status::error(windows_deleted.error().code, windows_deleted.error().message,
                             windows_deleted.error().context);
      }
    }
    return Status::success();
  });
}

Result<BaselineResetCounts> BaselineRepo::reset(std::string_view scope,
                                                std::string_view camera_id,
                                                std::string_view zone_id) const {
  if (!db_->is_open()) {
    return db_result_error("database connection is not open");
  }
  std::string stats_sql = "DELETE FROM stats_hourly";
  std::string windows_sql = "DELETE FROM baseline_windows";
  std::string meta_sql = "DELETE FROM baseline_meta";
  std::vector<std::string_view> params;
  if (scope == "all") {
    // Unconditional deletion.
  } else if (scope == "camera") {
    if (camera_id.empty()) {
      return Error{ErrorCode::invalid_argument, "camera_id is required for scope 'camera'",
                   "baseline_repo"};
    }
    stats_sql += " WHERE camera_id = ?1";
    windows_sql += " WHERE camera_id = ?1";
    meta_sql += " WHERE camera_id = ?1";
    params.push_back(camera_id);
  } else if (scope == "zone") {
    if (zone_id.empty()) {
      return Error{ErrorCode::invalid_argument, "zone_id is required for scope 'zone'",
                   "baseline_repo"};
    }
    if (camera_id.empty()) {
      stats_sql += " WHERE zone_id = ?1";
      windows_sql += " WHERE zone_id = ?1";
      meta_sql += " WHERE zone_id = ?1";
      params.push_back(zone_id);
    } else {
      stats_sql += " WHERE zone_id = ?1 AND camera_id = ?2";
      windows_sql += " WHERE zone_id = ?1 AND camera_id = ?2";
      meta_sql += " WHERE zone_id = ?1 AND camera_id = ?2";
      params.push_back(zone_id);
      params.push_back(camera_id);
    }
  } else {
    return Error{ErrorCode::invalid_argument, "unknown baseline reset scope '" +
                                                  std::string(scope) + "'",
                 "baseline_repo"};
  }

  BaselineResetCounts counts;
  const Status result = run_transaction(*db_, [&]() {
    const auto stats = delete_with_params(*db_, stats_sql, params);
    if (!stats) {
      return Status::error(stats.error().code, stats.error().message, stats.error().context);
    }
    const auto windows = delete_with_params(*db_, windows_sql, params);
    if (!windows) {
      return Status::error(windows.error().code, windows.error().message,
                           windows.error().context);
    }
    const auto meta = delete_with_params(*db_, meta_sql, params);
    if (!meta) {
      return Status::error(meta.error().code, meta.error().message, meta.error().context);
    }
    counts.stats_rows = stats.value();
    counts.window_rows = windows.value();
    counts.meta_rows = meta.value();
    return Status::success();
  });
  if (!result) {
    return Error{result.error().code, result.error().message, result.error().context};
  }
  return counts;
}

}  // namespace sentinel::baseline
