#include "store/event_repo.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/time.hpp"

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

Status EventRepo::set_verification(std::string_view id, std::string_view verification_json,
                                   std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET verification_json = ?2, updated_at_utc = ?3 WHERE id = ?1 "
      "RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  if (verification_json.empty()) {
    stmt.bind_null(2);
  } else {
    stmt.bind(2, verification_json);
  }
  stmt.bind(3, updated_at_utc);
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

Result<std::vector<EventRecord>> EventRepo::list_events_with_snapshot() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  return query_records(
      *db_,
      std::string("SELECT ") + kSelectColumns +
          " FROM events WHERE snapshot_path IS NOT NULL AND snapshot_path != '' "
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

Status EventRepo::set_operator_status(std::string_view id, std::string_view operator_status,
                                      const std::optional<std::string>& acknowledged_at_utc,
                                      const std::optional<std::string>& acknowledged_by,
                                      std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  if (operator_status.empty() || updated_at_utc.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "operator_status and updated_at_utc are required", "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE events SET operator_status = ?2, "
      "acknowledged_at_utc = COALESCE(?3, acknowledged_at_utc), "
      "acknowledged_by = COALESCE(?4, acknowledged_by), updated_at_utc = ?5 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, operator_status);
  bind_optional_text(stmt, 3, acknowledged_at_utc);
  bind_optional_text(stmt, 4, acknowledged_by);
  stmt.bind(5, updated_at_utc);
  return require_row(stmt, id);
}

Status EventRepo::insert_feedback(const EventFeedbackRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  if (record.event_id.empty() || record.verdict.empty() || record.actor.empty() ||
      record.created_at_utc.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "feedback requires event_id, verdict, actor and created_at_utc",
                         "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO event_feedback(event_id, verdict, note, actor, created_at_utc) "
      "VALUES (?1, ?2, ?3, ?4, ?5)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, record.event_id);
  stmt.bind(2, record.verdict);
  bind_optional_text(stmt, 3, record.note);
  stmt.bind(4, record.actor);
  stmt.bind(5, record.created_at_utc);
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::vector<EventFeedbackRecord>> EventRepo::list_feedback(
    std::string_view event_id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT id, event_id, verdict, note, actor, created_at_utc FROM event_feedback "
      "WHERE event_id = ?1 ORDER BY id ASC");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, event_id);
  std::vector<EventFeedbackRecord> records;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    EventFeedbackRecord record;
    record.id = statement.value().column_int64(0);
    record.event_id = statement.value().column_text(1);
    record.verdict = statement.value().column_text(2);
    record.note = read_optional_text(statement.value(), 3);
    record.actor = statement.value().column_text(4);
    record.created_at_utc = statement.value().column_text(5);
    records.push_back(std::move(record));
  }
  return records;
}

namespace {

struct FilterSql {
  std::string where = " WHERE 1=1";
  std::vector<std::string> params;
  int next_index = 1;

  void add(std::string_view clause, const std::optional<std::string>& value) {
    if (!value.has_value() || value->empty()) {
      return;
    }
    where += " AND ";
    where += clause;
    where += " = ?" + std::to_string(next_index++);
    params.push_back(*value);
  }

  void bind_all(Statement& statement) const {
    for (std::size_t i = 0; i < params.size(); ++i) {
      statement.bind(static_cast<int>(i) + 1, params[i]);
    }
  }
};

FilterSql build_filter(const EventQuery& query) {
  FilterSql sql;
  sql.add("camera_id", query.camera_id);
  sql.add("zone_id", query.zone_id);
  sql.add("rule_id", query.rule_id);
  sql.add("severity", query.severity);
  sql.add("event_state", query.event_state);
  sql.add("operator_status", query.operator_status);
  if (query.from_utc.has_value() && !query.from_utc->empty()) {
    sql.where += " AND started_at_utc >= ?" + std::to_string(sql.next_index++);
    sql.params.push_back(*query.from_utc);
  }
  if (query.to_utc.has_value() && !query.to_utc->empty()) {
    sql.where += " AND started_at_utc <= ?" + std::to_string(sql.next_index++);
    sql.params.push_back(*query.to_utc);
  }
  return sql;
}

}  // namespace

Result<std::vector<EventRecord>> EventRepo::list_filtered(const EventQuery& query) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  FilterSql filter = build_filter(query);
  const std::int64_t limit = static_cast<std::int64_t>(std::clamp<std::size_t>(query.limit, 1, 1000));
  const std::int64_t offset = static_cast<std::int64_t>(std::min<std::size_t>(query.offset, 1000000));
  const std::string sql = std::string("SELECT ") + kSelectColumns + " FROM events" + filter.where +
                          " ORDER BY started_at_utc DESC, id DESC LIMIT ?" +
                          std::to_string(filter.next_index) + " OFFSET ?" +
                          std::to_string(filter.next_index + 1);
  Result<Statement> statement = db_->prepare(sql);
  if (!statement) {
    return statement.error();
  }
  filter.bind_all(statement.value());
  statement.value().bind(filter.next_index, limit);
  statement.value().bind(filter.next_index + 1, offset);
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

Result<int> EventRepo::count_filtered(const EventQuery& query) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  const FilterSql filter = build_filter(query);
  Result<Statement> statement = db_->prepare("SELECT COUNT(*) FROM events" + filter.where);
  if (!statement) {
    return statement.error();
  }
  filter.bind_all(statement.value());
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  return has_row ? static_cast<int>(statement.value().column_int64(0)) : 0;
}

Result<std::vector<EventRecord>> EventRepo::list_started_between(std::string_view from_utc,
                                                                 std::string_view to_utc,
                                                                 std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(std::clamp<std::size_t>(limit, 1, 5000));
  return query_records(
      *db_,
      std::string("SELECT ") + kSelectColumns +
          " FROM events WHERE started_at_utc >= ?1 AND started_at_utc <= ?2 "
          "ORDER BY started_at_utc ASC, id ASC LIMIT ?3",
      [from_utc, to_utc, bound_limit](Statement& stmt) {
        stmt.bind(1, from_utc);
        stmt.bind(2, to_utc);
        stmt.bind(3, bound_limit);
      });
}

Result<EventStats> EventRepo::stats(int days, std::string_view now_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  EventStats stats;
  stats.since_days = std::clamp(days, 1, 366);

  const auto scalar = [this](const std::string& sql, const std::function<void(Statement&)>& bind) {
    Result<Statement> statement = db_->prepare(sql);
    if (!statement) {
      return Result<int>(statement.error());
    }
    if (bind) {
      bind(statement.value());
    }
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return Result<int>(stepped.error());
    }
    return Result<int>(has_row ? static_cast<int>(statement.value().column_int64(0)) : 0);
  };

  const auto total = scalar("SELECT COUNT(*) FROM events", {});
  if (!total) {
    return total.error();
  }
  stats.total = total.value();
  const auto active = scalar("SELECT COUNT(*) FROM events WHERE event_state = 'active'", {});
  if (!active) {
    return active.error();
  }
  stats.active = active.value();
  const auto unreviewed =
      scalar("SELECT COUNT(*) FROM events WHERE operator_status = 'unreviewed'", {});
  if (!unreviewed) {
    return unreviewed.error();
  }
  stats.unreviewed = unreviewed.value();

  {
    Result<Statement> statement = db_->prepare("SELECT severity, COUNT(*) FROM events GROUP BY severity");
    if (!statement) {
      return statement.error();
    }
    for (;;) {
      bool has_row = false;
      Status stepped = statement.value().step(has_row);
      if (!stepped) {
        return stepped.error();
      }
      if (!has_row) {
        break;
      }
      stats.by_severity[statement.value().column_text(0)] =
          static_cast<int>(statement.value().column_int64(1));
    }
  }
  {
    Result<Statement> statement = db_->prepare(
        "SELECT rule_id, COUNT(*) AS n FROM events GROUP BY rule_id ORDER BY n DESC, rule_id ASC "
        "LIMIT 20");
    if (!statement) {
      return statement.error();
    }
    for (;;) {
      bool has_row = false;
      Status stepped = statement.value().step(has_row);
      if (!stepped) {
        return stepped.error();
      }
      if (!has_row) {
        break;
      }
      stats.by_rule.emplace_back(statement.value().column_text(0),
                                 static_cast<int>(statement.value().column_int64(1)));
    }
  }

  // Per-day buckets for the last `since_days` UTC days ending at now_utc.
  const auto now_ms = core::parse_utc_ms(now_utc);
  if (!now_ms) {
    return now_ms.error();
  }
  constexpr std::int64_t kDayMs = 86'400'000;
  const std::int64_t today_index = now_ms.value() / kDayMs;
  const std::int64_t first_day_ms =
      (today_index - static_cast<std::int64_t>(stats.since_days - 1)) * kDayMs;
  const std::string cutoff = core::format_utc_ms(first_day_ms);
  std::map<std::string, int> counts;
  {
    Result<Statement> statement = db_->prepare(
        "SELECT substr(started_at_utc, 1, 10) AS day, COUNT(*) FROM events "
        "WHERE started_at_utc >= ?1 AND started_at_utc <= ?2 GROUP BY day");
    if (!statement) {
      return statement.error();
    }
    statement.value().bind(1, cutoff);
    statement.value().bind(2, now_utc);
    for (;;) {
      bool has_row = false;
      Status stepped = statement.value().step(has_row);
      if (!stepped) {
        return stepped.error();
      }
      if (!has_row) {
        break;
      }
      counts[statement.value().column_text(0)] = static_cast<int>(statement.value().column_int64(1));
    }
  }
  for (int i = 0; i < stats.since_days; ++i) {
    const std::int64_t day_ms =
        (today_index - static_cast<std::int64_t>(stats.since_days - 1 - i)) * kDayMs;
    const std::string date = core::format_utc_ms(day_ms).substr(0, 10);
    const auto it = counts.find(date);
    stats.by_day.emplace_back(date, it != counts.end() ? it->second : 0);
  }
  return stats;
}

}  // namespace sentinel::store
