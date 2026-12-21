#include "store/system_event_repo.hpp"

#include <string>
#include <string_view>

namespace sentinel::store {

Status SystemEventRepo::insert(const SystemEventRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open",
                         "system_event_repo");
  }
  if (record.ts_utc.empty() || record.level.empty() || record.component.empty() ||
      record.code.empty() || record.message.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "system event requires ts, level, component, code and message",
                         "system_event_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO system_events(ts_utc, level, component, code, message, detail_json) "
      "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, record.ts_utc);
  stmt.bind(2, record.level);
  stmt.bind(3, record.component);
  stmt.bind(4, record.code);
  stmt.bind(5, record.message);
  if (record.detail_json.has_value() && !record.detail_json->empty()) {
    stmt.bind(6, std::string_view(*record.detail_json));
  } else {
    stmt.bind_null(6);
  }
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::vector<SystemEventRecord>> SystemEventRepo::list_recent(std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "system_event_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  Result<Statement> statement = db_->prepare(
      "SELECT ts_utc, level, component, code, message, detail_json FROM system_events "
      "ORDER BY id DESC LIMIT ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, bound_limit);
  std::vector<SystemEventRecord> records;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    SystemEventRecord record;
    record.ts_utc = statement.value().column_text(0);
    record.level = statement.value().column_text(1);
    record.component = statement.value().column_text(2);
    record.code = statement.value().column_text(3);
    record.message = statement.value().column_text(4);
    if (!statement.value().column_is_null(5)) {
      record.detail_json = statement.value().column_text(5);
    }
    records.push_back(std::move(record));
  }
  return records;
}

}  // namespace sentinel::store
