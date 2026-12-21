#include "store/alert_repo.hpp"

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <utility>

namespace sentinel::store {
namespace {

constexpr const char* kSelectColumns =
    "id, event_id, channel_id, purpose, idempotency_key, destination, payload_summary, status, "
    "attempts, max_attempts, next_attempt_at_utc, last_error, http_status, created_at_utc, "
    "sent_at_utc, updated_at_utc";

std::optional<std::string> read_optional_text(const Statement& statement, int index) {
  if (statement.column_is_null(index)) {
    return std::nullopt;
  }
  return statement.column_text(index);
}

void bind_optional_text(Statement& statement, int index, const std::optional<std::string>& value) {
  if (value.has_value() && !value->empty()) {
    statement.bind(index, std::string_view(*value));
  } else {
    statement.bind_null(index);
  }
}

AlertRecord read_record(const Statement& statement) {
  AlertRecord record;
  record.id = statement.column_int64(0);
  record.event_id = statement.column_text(1);
  record.channel_id = statement.column_text(2);
  record.purpose = statement.column_text(3);
  record.idempotency_key = statement.column_text(4);
  record.destination = read_optional_text(statement, 5);
  record.payload_summary = read_optional_text(statement, 6);
  record.status = statement.column_text(7);
  record.attempts = static_cast<int>(statement.column_int64(8));
  record.max_attempts = static_cast<int>(statement.column_int64(9));
  record.next_attempt_at_utc = read_optional_text(statement, 10);
  record.last_error = read_optional_text(statement, 11);
  if (!statement.column_is_null(12)) {
    record.http_status = static_cast<int>(statement.column_int64(12));
  }
  record.created_at_utc = statement.column_text(13);
  record.sent_at_utc = read_optional_text(statement, 14);
  record.updated_at_utc = statement.column_text(15);
  return record;
}

Status require_row(Statement& statement, std::int64_t id) {
  bool has_row = false;
  Status stepped = statement.step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::not_found, "alert '" + std::to_string(id) + "' not found",
                         "alert_repo");
  }
  return Status::success();
}

}  // namespace

Result<AlertEnqueueResult> AlertRepo::enqueue(const AlertRecord& record) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  if (record.event_id.empty() || record.channel_id.empty() || record.purpose.empty() ||
      record.idempotency_key.empty() || record.status.empty() || record.created_at_utc.empty() ||
      record.updated_at_utc.empty()) {
    return Error{ErrorCode::invalid_argument,
                 "alert requires event_id, channel_id, purpose, idempotency_key, status and "
                 "timestamps",
                 "alert_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO alerts(event_id, channel_id, purpose, idempotency_key, destination, "
      "payload_summary, status, attempts, max_attempts, next_attempt_at_utc, last_error, "
      "http_status, created_at_utc, sent_at_utc, updated_at_utc) "
      "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15) "
      "ON CONFLICT(idempotency_key) DO NOTHING RETURNING id");
  if (!statement) {
    return statement.error();
  }
  Statement& stmt = statement.value();
  stmt.bind(1, record.event_id);
  stmt.bind(2, record.channel_id);
  stmt.bind(3, record.purpose);
  stmt.bind(4, record.idempotency_key);
  bind_optional_text(stmt, 5, record.destination);
  bind_optional_text(stmt, 6, record.payload_summary);
  stmt.bind(7, record.status);
  stmt.bind(8, static_cast<std::int64_t>(record.attempts));
  stmt.bind(9, static_cast<std::int64_t>(record.max_attempts));
  bind_optional_text(stmt, 10, record.next_attempt_at_utc);
  bind_optional_text(stmt, 11, record.last_error);
  if (record.http_status.has_value()) {
    stmt.bind(12, static_cast<std::int64_t>(*record.http_status));
  } else {
    stmt.bind_null(12);
  }
  stmt.bind(13, record.created_at_utc);
  bind_optional_text(stmt, 14, record.sent_at_utc);
  stmt.bind(15, record.updated_at_utc);
  bool has_row = false;
  Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  AlertEnqueueResult result;
  if (has_row) {
    result.id = stmt.column_int64(0);
    result.inserted = true;
    return result;
  }
  // Idempotency key already exists: return the existing row id.
  Result<Statement> existing =
      db_->prepare("SELECT id FROM alerts WHERE idempotency_key = ?1");
  if (!existing) {
    return existing.error();
  }
  existing.value().bind(1, record.idempotency_key);
  bool existing_row = false;
  Status existing_step = existing.value().step(existing_row);
  if (!existing_step) {
    return existing_step.error();
  }
  if (existing_row) {
    result.id = existing.value().column_int64(0);
  }
  result.inserted = false;
  return result;
}

Result<std::vector<AlertRecord>> AlertRepo::list_due(std::string_view now_utc,
                                                     std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  Result<Statement> statement = db_->prepare(
      std::string("SELECT ") + kSelectColumns +
      " FROM alerts WHERE status IN ('pending','failed_retryable') "
      "AND (next_attempt_at_utc IS NULL OR next_attempt_at_utc <= ?1) "
      "ORDER BY COALESCE(next_attempt_at_utc, '') ASC, id ASC LIMIT ?2");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, now_utc);
  statement.value().bind(2, bound_limit);
  std::vector<AlertRecord> records;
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

Result<std::optional<AlertRecord>> AlertRepo::get(std::int64_t id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kSelectColumns + " FROM alerts WHERE id = ?1");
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
    return std::optional<AlertRecord>{};
  }
  return std::optional<AlertRecord>{read_record(statement.value())};
}

Status AlertRepo::record_attempt(std::int64_t id, std::string_view status, int attempts,
                                 const std::optional<std::string>& next_attempt_at_utc,
                                 const std::optional<std::string>& last_error,
                                 std::optional<int> http_status,
                                 std::string_view updated_at_utc,
                                 const std::optional<std::string>& sent_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "alert_repo");
  }
  if (status.empty()) {
    return Status::error(ErrorCode::invalid_argument, "alert status must not be empty",
                         "alert_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE alerts SET status = ?2, attempts = ?3, next_attempt_at_utc = ?4, last_error = ?5, "
      "http_status = ?6, sent_at_utc = COALESCE(?7, sent_at_utc), updated_at_utc = ?8 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, status);
  stmt.bind(3, static_cast<std::int64_t>(attempts));
  bind_optional_text(stmt, 4, next_attempt_at_utc);
  bind_optional_text(stmt, 5, last_error);
  if (http_status.has_value()) {
    stmt.bind(6, static_cast<std::int64_t>(*http_status));
  } else {
    stmt.bind_null(6);
  }
  bind_optional_text(stmt, 7, sent_at_utc);
  stmt.bind(8, updated_at_utc);
  return require_row(stmt, id);
}

Status AlertRepo::set_status(std::int64_t id, std::string_view status,
                             std::string_view updated_at_utc,
                             const std::optional<std::string>& last_error) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "alert_repo");
  }
  if (status.empty()) {
    return Status::error(ErrorCode::invalid_argument, "alert status must not be empty",
                         "alert_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE alerts SET status = ?2, last_error = ?3, updated_at_utc = ?4 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, id);
  stmt.bind(2, status);
  bind_optional_text(stmt, 3, last_error);
  stmt.bind(4, updated_at_utc);
  return require_row(stmt, id);
}

Result<std::vector<AlertRecord>> AlertRepo::list_by_event(std::string_view event_id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  Result<Statement> statement = db_->prepare(
      std::string("SELECT ") + kSelectColumns + " FROM alerts WHERE event_id = ?1 ORDER BY id ASC");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, event_id);
  std::vector<AlertRecord> records;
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

Result<std::vector<AlertRecord>> AlertRepo::list_recent(std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  Result<Statement> statement = db_->prepare(std::string("SELECT ") + kSelectColumns +
                                             " FROM alerts ORDER BY id DESC LIMIT ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, bound_limit);
  std::vector<AlertRecord> records;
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

Result<std::vector<AlertRecord>> AlertRepo::list_filtered(
    const std::optional<std::string>& status, const std::optional<std::string>& channel_id,
    std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  std::string sql = std::string("SELECT ") + kSelectColumns + " FROM alerts WHERE 1=1";
  std::vector<std::string> params;
  if (status.has_value() && !status->empty()) {
    sql += " AND status = ?" + std::to_string(params.size() + 1);
    params.push_back(*status);
  }
  if (channel_id.has_value() && !channel_id->empty()) {
    sql += " AND channel_id = ?" + std::to_string(params.size() + 1);
    params.push_back(*channel_id);
  }
  const std::size_t bound_limit = std::clamp<std::size_t>(limit == 0 ? 1 : limit, 1, 1000);
  sql += " ORDER BY id DESC LIMIT ?" + std::to_string(params.size() + 1);
  Result<Statement> statement = db_->prepare(sql);
  if (!statement) {
    return statement.error();
  }
  for (std::size_t i = 0; i < params.size(); ++i) {
    statement.value().bind(static_cast<int>(i) + 1, params[i]);
  }
  statement.value().bind(static_cast<int>(params.size()) + 1,
                         static_cast<std::int64_t>(bound_limit));
  std::vector<AlertRecord> records;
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

Status AlertRepo::requeue(std::int64_t id, std::string_view now_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "alert_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE alerts SET status = 'pending', next_attempt_at_utc = ?2, updated_at_utc = ?2 "
      "WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, id);
  statement.value().bind(2, now_utc);
  return require_row(statement.value(), id);
}

Result<int> AlertRepo::count_pending() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT COUNT(*) FROM alerts WHERE status IN ('pending','failed_retryable')");
  if (!statement) {
    return statement.error();
  }
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  return has_row ? static_cast<int>(statement.value().column_int64(0)) : 0;
}

Result<int> AlertRepo::count_notifications_for_rule_since(std::string_view camera_id,
                                                          std::string_view rule_id,
                                                          std::string_view since_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT COUNT(DISTINCT a.event_id) FROM alerts a "
      "JOIN events e ON e.id = a.event_id "
      "WHERE a.purpose = 'alert' AND a.status IN ('sent','pending','failed_retryable') "
      "AND e.camera_id = ?1 AND e.rule_id = ?2 AND a.created_at_utc >= ?3");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, camera_id);
  statement.value().bind(2, rule_id);
  statement.value().bind(3, since_utc);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  return has_row ? static_cast<int>(statement.value().column_int64(0)) : 0;
}

Result<int> AlertRepo::purge_older_than(std::string_view cutoff_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "alert_repo"};
  }
  Result<Statement> statement =
      db_->prepare("DELETE FROM alerts WHERE created_at_utc < ?1 RETURNING id");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, cutoff_utc);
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

}  // namespace sentinel::store
