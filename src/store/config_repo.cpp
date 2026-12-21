#include "store/config_repo.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace sentinel::store {
namespace {

ConfigVersionRecord read_record(const Statement& statement, bool include_config) {
  ConfigVersionRecord record;
  record.version = static_cast<int>(statement.column_int64(0));
  record.applied_at_utc = statement.column_text(1);
  record.actor = statement.column_text(2);
  record.source = statement.column_text(3);
  if (include_config) {
    record.config_json = statement.column_text(4);
  }
  if (!statement.column_is_null(5)) {
    record.note = statement.column_text(5);
  }
  return record;
}

}  // namespace

Result<int> ConfigRepo::latest_version() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "config_repo"};
  }
  Result<Statement> statement = db_->prepare("SELECT COALESCE(MAX(version), 0) FROM config_history");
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

Status ConfigRepo::insert_history(const ConfigVersionRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "config_repo");
  }
  if (record.version <= 0 || record.applied_at_utc.empty() || record.actor.empty() ||
      record.source.empty() || record.config_json.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "config history requires version, applied_at, actor, source and "
                         "config_json",
                         "config_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO config_history(version, applied_at_utc, actor, source, config_json, note) "
      "VALUES (?1, ?2, ?3, ?4, ?5, ?6)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, static_cast<std::int64_t>(record.version));
  stmt.bind(2, record.applied_at_utc);
  stmt.bind(3, record.actor);
  stmt.bind(4, record.source);
  stmt.bind(5, record.config_json);
  if (record.note.has_value() && !record.note->empty()) {
    stmt.bind(6, std::string_view(*record.note));
  } else {
    stmt.bind_null(6);
  }
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::vector<ConfigVersionRecord>> ConfigRepo::list_history(std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "config_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  Result<Statement> statement = db_->prepare(
      "SELECT version, applied_at_utc, actor, source, config_json, note FROM config_history "
      "ORDER BY version DESC LIMIT ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, bound_limit);
  std::vector<ConfigVersionRecord> records;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    records.push_back(read_record(statement.value(), false));
  }
  return records;
}

Result<std::optional<ConfigVersionRecord>> ConfigRepo::get_history(int version) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "config_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT version, applied_at_utc, actor, source, config_json, note FROM config_history "
      "WHERE version = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, static_cast<std::int64_t>(version));
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<ConfigVersionRecord>{};
  }
  return std::optional<ConfigVersionRecord>{read_record(statement.value(), true)};
}

Result<std::optional<std::string>> ConfigRepo::get_setting(std::string_view key) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "config_repo"};
  }
  Result<Statement> statement = db_->prepare("SELECT value_json FROM settings WHERE key = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, key);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<std::string>{};
  }
  return std::optional<std::string>{statement.value().column_text(0)};
}

Status ConfigRepo::set_setting(std::string_view key, std::string_view value_json,
                               std::string_view updated_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "config_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO settings(key, value_json, updated_at_utc) VALUES (?1, ?2, ?3) "
      "ON CONFLICT(key) DO UPDATE SET value_json = excluded.value_json, "
      "updated_at_utc = excluded.updated_at_utc");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, key);
  statement.value().bind(2, value_json);
  statement.value().bind(3, updated_at_utc);
  bool has_row = false;
  return statement.value().step(has_row);
}

}  // namespace sentinel::store
