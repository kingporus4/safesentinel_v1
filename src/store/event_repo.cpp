#include "store/event_repo.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace sentinel::store {
namespace {

constexpr const char* kSelectColumns =
    "id, camera_id, zone_id, rule_id, rule_name, rule_type, severity, event_state, "
    "operator_status, score, reason, started_at_utc, closed_at_utc, subjects_json, "
    "metrics_json, verification_json, model_id, config_version, created_at_utc, updated_at_utc, "
    "started_at_local, snapshot_path, clip_path, clip_status, notified, "
    "acknowledged_at_utc, acknowledged_by";

void bind_optional_text(Statement& statement, int index, const std::optional<std::string>& value) {
  if (value.has_value() && !value->empty()) {
    statement.bind(index, std::string_view(*value));
  } else {
    statement.bind_null(index);
  }
}

std::optional<std::string> read_optional_text(const Statement& statement, int index) {
  if (statement.column_is_null(index)) {
    return std::nullopt;
  }
  return statement.column_text(index);
}

EventRecord read_record(const Statement& statement) {
  EventRecord record;
  record.id = statement.column_text(0);
  record.camera_id = statement.column_text(1);
  record.zone_id = read_optional_text(statement, 2);
  record.rule_id = statement.column_text(3);
  record.rule_name = statement.column_text(4);
  record.rule_type = statement.column_text(5);
  record.severity = statement.column_text(6);
  record.event_state = statement.column_text(7);
  record.operator_status = statement.column_text(8);
  if (!statement.column_is_null(9)) {
    record.score = statement.column_double(9);
  }
  record.reason = read_optional_text(statement, 10);
  record.started_at_utc = statement.column_text(11);
  record.closed_at_utc = read_optional_text(statement, 12);
  record.subjects_json = read_optional_text(statement, 13);
  record.metrics_json = read_optional_text(statement, 14);
  record.verification_json = read_optional_text(statement, 15);
  record.model_id = read_optional_text(statement, 16);
  if (!statement.column_is_null(17)) {
    record.config_version = statement.column_int64(17);
  }
  record.created_at_utc = statement.column_text(18);
  record.updated_at_utc = statement.column_text(19);
  record.started_at_local = read_optional_text(statement, 20);
  record.snapshot_path = read_optional_text(statement, 21);
  record.clip_path = read_optional_text(statement, 22);
  record.clip_status = statement.column_text(23);
  record.notified = statement.column_int64(24) != 0;
  record.acknowledged_at_utc = read_optional_text(statement, 25);
  record.acknowledged_by = read_optional_text(statement, 26);
  return record;
}

Result<std::vector<EventRecord>> query_records(const Database& db, const std::string& sql,
                                               const std::function<void(Statement&)>& bind) {
  Result<Statement> statement = db.prepare(sql);
  if (!statement) {
    return statement.error();
  }
  if (bind) {
    bind(statement.value());
  }
  std::vector<EventRecord> records;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    records.push_back(read_record(statement.value()));
  }
  return records;
}

Result<int> exec_returning_count(const Database& db, const std::string& sql,
                                 const std::function<void(Statement&)>& bind) {
  Result<Statement> statement = db.prepare(sql);
  if (!statement) {
    return statement.error();
  }
  if (bind) {
    bind(statement.value());
  }
  int count = 0;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    ++count;
  }
  return count;
}

Status require_row(Statement& statement, std::string_view id) {
  bool has_row = false;
  Status stepped = statement.step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::not_found, "event '" + std::string(id) + "' not found",
                         "event_repo");
  }
  return Status::success();
}

}  // namespace

Status EventRepo::insert(const EventRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  if (record.id.empty() || record.camera_id.empty() || record.rule_id.empty() ||
      record.rule_name.empty() || record.rule_type.empty() || record.severity.empty() ||
      record.event_state.empty() || record.clip_status.empty() || record.started_at_utc.empty() ||
      record.created_at_utc.empty() || record.updated_at_utc.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "event requires id, camera_id, rule fields, severity, state, clip "
                         "status and timestamps",
                         "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO events(id, camera_id, zone_id, rule_id, rule_name, rule_type, severity, "
      "event_state, operator_status, score, reason, started_at_utc, closed_at_utc, "
      "subjects_json, metrics_json, verification_json, model_id, config_version, "
      "created_at_utc, updated_at_utc, started_at_local, snapshot_path, clip_path, clip_status, "
      "notified, acknowledged_at_utc, acknowledged_by) "
      "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, "
      "?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, record.id);
  stmt.bind(2, record.camera_id);
  bind_optional_text(stmt, 3, record.zone_id);
  stmt.bind(4, record.rule_id);
  stmt.bind(5, record.rule_name);
  stmt.bind(6, record.rule_type);
  stmt.bind(7, record.severity);
  stmt.bind(8, record.event_state);
  stmt.bind(9, record.operator_status);
  if (record.score.has_value()) {
    stmt.bind(10, *record.score);
  } else {
    stmt.bind_null(10);
  }
  bind_optional_text(stmt, 11, record.reason);
  stmt.bind(12, record.started_at_utc);
  bind_optional_text(stmt, 13, record.closed_at_utc);
  bind_optional_text(stmt, 14, record.subjects_json);
  bind_optional_text(stmt, 15, record.metrics_json);
  bind_optional_text(stmt, 16, record.verification_json);
  bind_optional_text(stmt, 17, record.model_id);
  if (record.config_version.has_value()) {
    stmt.bind(18, *record.config_version);
  } else {
    stmt.bind_null(18);
  }
  stmt.bind(19, record.created_at_utc);
  stmt.bind(20, record.updated_at_utc);
  bind_optional_text(stmt, 21, record.started_at_local);
  bind_optional_text(stmt, 22, record.snapshot_path);
  bind_optional_text(stmt, 23, record.clip_path);
  stmt.bind(24, record.clip_status);
  stmt.bind(25, static_cast<std::int64_t>(record.notified ? 1 : 0));
  bind_optional_text(stmt, 26, record.acknowledged_at_utc);
  bind_optional_text(stmt, 27, record.acknowledged_by);
  bool has_row = false;
  return stmt.step(has_row);
}

Status EventRepo::update_progress(std::string_view id, std::string_view severity,
                                  std::optional<double> score, const std::string& reason,
                                  const std::string& metrics_json, const std::string& subjects_json,
                                  std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET severity = ?2, score = ?3, reason = ?4, metrics_json = ?5, "
      "subjects_json = ?6, updated_at_utc = ?7 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, severity);
  if (score.has_value()) {
    stmt.bind(3, *score);
  } else {
    stmt.bind_null(3);
  }
  stmt.bind(4, reason);
  stmt.bind(5, metrics_json);
  stmt.bind(6, subjects_json);
  stmt.bind(7, updated_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::close(std::string_view id, std::string_view closed_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET event_state = 'closed', closed_at_utc = ?2, updated_at_utc = ?2 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, closed_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::set_snapshot_path(std::string_view id, std::string_view snapshot_path,
                                    std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET snapshot_path = ?2, updated_at_utc = ?3 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  if (snapshot_path.empty()) {
    stmt.bind_null(2);
  } else {
    stmt.bind(2, snapshot_path);
  }
  stmt.bind(3, updated_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::set_clip_result(std::string_view id, std::string_view clip_status,
                                  const std::optional<std::string>& clip_path,
                                  std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  if (clip_status.empty()) {
    return Status::error(ErrorCode::invalid_argument, "clip_status must not be empty",
                         "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET clip_status = ?2, clip_path = ?3, updated_at_utc = ?4 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, clip_status);
  bind_optional_text(stmt, 3, clip_path);
  stmt.bind(4, updated_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::clear_evidence_paths(std::string_view id, bool clear_snapshot, bool clear_clip,
                                       std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  const std::string sql =
      std::string("UPDATE events SET ") +
      (clear_snapshot ? "snapshot_path = NULL" : "snapshot_path = snapshot_path") +
      (clear_clip ? ", clip_path = NULL" : ", clip_path = clip_path") +
      ", updated_at_utc = ?2 WHERE id = ?1 RETURNING id";
  Result<Statement> statement = db_->prepare(sql);
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, updated_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::set_notified(std::string_view id, bool notified,
                               std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET notified = ?2, updated_at_utc = ?3 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, static_cast<std::int64_t>(notified ? 1 : 0));
  stmt.bind(3, updated_at_utc);
  return require_row(stmt, id);
}

Result<int> EventRepo::close_active_events(std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  return exec_returning_count(
      *db_,
      "UPDATE events SET event_state = 'closed', closed_at_utc = updated_at_utc, "
      "updated_at_utc = ?1 WHERE event_state = 'active' RETURNING id",
      [updated_at_utc](Statement& stmt) { stmt.bind(1, updated_at_utc); });
}

Result<int> EventRepo::mark_interrupted_clips(std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  return exec_returning_count(
      *db_,
      "UPDATE events SET clip_status = 'failed', updated_at_utc = ?1 "
      "WHERE clip_status = 'pending' AND (clip_path IS NULL OR clip_path = '') RETURNING id",
      [updated_at_utc](Statement& stmt) { stmt.bind(1, updated_at_utc); });
}

Result<std::optional<EventRecord>> EventRepo::get(std::string_view id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kSelectColumns + " FROM events WHERE id = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, id);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<EventRecord>{};
  }
  return std::optional<EventRecord>{read_record(statement.value())};
}

Result<std::vector<EventRecord>> EventRepo::list_by_camera(std::string_view camera_id,
                                                           std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  return query_records(
      *db_,
      std::string("SELECT ") + kSelectColumns +
          " FROM events WHERE camera_id = ?1 ORDER BY started_at_utc DESC, id DESC LIMIT ?2",
      [camera_id, bound_limit](Statement& stmt) {
        stmt.bind(1, camera_id);
        stmt.bind(2, bound_limit);
      });
}

Result<std::vector<EventRecord>> EventRepo::list_active() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  return query_records(*db_,
                       std::string("SELECT ") + kSelectColumns +
                           " FROM events WHERE event_state = 'active' "
                           "ORDER BY started_at_utc DESC, id DESC",
                       {});
}

Result<std::vector<EventRecord>> EventRepo::list_events_with_clip() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  return query_records(
      *db_,
      std::string("SELECT ") + kSelectColumns +
          " FROM events WHERE clip_path IS NOT NULL AND clip_path != '' "
          "ORDER BY CASE severity WHEN 'low' THEN 0 WHEN 'medium' THEN 1 "
          "WHEN 'high' THEN 2 WHEN 'critical' THEN 3 ELSE 4 END ASC, "
          "started_at_utc ASC, id ASC",
      {});
}

Result<std::vector<EventRecord>> EventRepo::list_with_evidence_before(
    std::string_view started_before_utc, std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  return query_records(
      *db_,
      std::string("SELECT ") + kSelectColumns +
          " FROM events WHERE started_at_utc < ?1 "
          "AND ((snapshot_path IS NOT NULL AND snapshot_path != '') "
          "OR (clip_path IS NOT NULL AND clip_path != '')) "
          "ORDER BY started_at_utc ASC, id ASC LIMIT ?2",
      [started_before_utc, bound_limit](Statement& stmt) {
        stmt.bind(1, started_before_utc);
        stmt.bind(2, bound_limit);
      });
}

}  // namespace sentinel::store
