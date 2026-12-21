#include "store/event_repo.hpp"

#include <string>
#include <utility>

namespace sentinel::store {
namespace {

constexpr const char* kSelectColumns =
    "id, camera_id, zone_id, rule_id, rule_name, rule_type, severity, event_state, "
    "operator_status, score, reason, started_at_utc, closed_at_utc, subjects_json, "
    "metrics_json, verification_json, model_id, config_version, created_at_utc, updated_at_utc";

void bind_optional_text(Statement& statement, int index, const std::optional<std::string>& value) {
  if (value.has_value() && !value->empty()) {
    statement.bind(index, std::string_view(*value));
  } else {
    statement.bind_null(index);
  }
}

EventRecord read_record(const Statement& statement) {
  EventRecord record;
  record.id = statement.column_text(0);
  record.camera_id = statement.column_text(1);
  if (!statement.column_is_null(2)) {
    record.zone_id = statement.column_text(2);
  }
  record.rule_id = statement.column_text(3);
  record.rule_name = statement.column_text(4);
  record.rule_type = statement.column_text(5);
  record.severity = statement.column_text(6);
  record.event_state = statement.column_text(7);
  record.operator_status = statement.column_text(8);
  if (!statement.column_is_null(9)) {
    record.score = statement.column_double(9);
  }
  if (!statement.column_is_null(10)) {
    record.reason = statement.column_text(10);
  }
  record.started_at_utc = statement.column_text(11);
  if (!statement.column_is_null(12)) {
    record.closed_at_utc = statement.column_text(12);
  }
  if (!statement.column_is_null(13)) {
    record.subjects_json = statement.column_text(13);
  }
  if (!statement.column_is_null(14)) {
    record.metrics_json = statement.column_text(14);
  }
  if (!statement.column_is_null(15)) {
    record.verification_json = statement.column_text(15);
  }
  if (!statement.column_is_null(16)) {
    record.model_id = statement.column_text(16);
  }
  if (!statement.column_is_null(17)) {
    record.config_version = statement.column_int64(17);
  }
  record.created_at_utc = statement.column_text(18);
  record.updated_at_utc = statement.column_text(19);
  return record;
}

}  // namespace

Status EventRepo::insert(const EventRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "event_repo");
  }
  if (record.id.empty() || record.camera_id.empty() || record.rule_id.empty() ||
      record.rule_name.empty() || record.rule_type.empty() || record.severity.empty() ||
      record.event_state.empty() || record.started_at_utc.empty() ||
      record.created_at_utc.empty() || record.updated_at_utc.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "event requires id, camera_id, rule fields, severity, state and "
                         "timestamps",
                         "event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO events(id, camera_id, zone_id, rule_id, rule_name, rule_type, severity, "
      "event_state, operator_status, score, reason, started_at_utc, closed_at_utc, "
      "subjects_json, metrics_json, verification_json, model_id, config_version, "
      "created_at_utc, updated_at_utc) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, "
      "?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20)");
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
  bool has_row = false;
  Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::not_found, "event '" + std::string(id) + "' not found",
                         "event_repo");
  }
  return Status::success();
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
  bool has_row = false;
  Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::not_found, "event '" + std::string(id) + "' not found",
                         "event_repo");
  }
  return Status::success();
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
  Result<Statement> statement = db_->prepare(
      std::string("SELECT ") + kSelectColumns +
      " FROM events WHERE camera_id = ?1 ORDER BY started_at_utc DESC, id DESC LIMIT ?2");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, camera_id);
  statement.value().bind(2, bound_limit);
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

Result<std::vector<EventRecord>> EventRepo::list_active() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "event_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kSelectColumns +
                   " FROM events WHERE event_state = 'active' ORDER BY started_at_utc DESC, id DESC");
  if (!statement) {
    return statement.error();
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

}  // namespace sentinel::store
