#include "store/auth_repo.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace sentinel::store {
namespace {

constexpr const char* kUserColumns = "id, username, password_hash, role, created_at_utc, last_login_at_utc";

std::optional<std::string> read_optional_text(const Statement& statement, int index) {
  if (statement.column_is_null(index)) {
    return std::nullopt;
  }
  return statement.column_text(index);
}

UserRecord read_user(const Statement& statement) {
  UserRecord record;
  record.id = statement.column_int64(0);
  record.username = statement.column_text(1);
  record.password_hash = statement.column_text(2);
  record.role = statement.column_text(3);
  record.created_at_utc = statement.column_text(4);
  record.last_login_at_utc = read_optional_text(statement, 5);
  return record;
}

Result<int> count_scalar(const Database& db, const char* sql) {
  if (!db.is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement = db.prepare(sql);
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

Status require_row(Statement& statement, std::string_view what) {
  bool has_row = false;
  Status stepped = statement.step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::not_found, std::string(what) + " not found", "auth_repo");
  }
  return Status::success();
}

}  // namespace

Result<int> AuthRepo::count_users() const {
  return count_scalar(*db_, "SELECT COUNT(*) FROM users");
}

Result<int> AuthRepo::count_admins() const {
  return count_scalar(*db_, "SELECT COUNT(*) FROM users WHERE role = 'admin'");
}

Result<UserRecord> AuthRepo::create_user(std::string_view username, std::string_view password_hash,
                                         std::string_view role,
                                         std::string_view created_at_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  if (username.empty() || password_hash.empty() || role.empty() || created_at_utc.empty()) {
    return Error{ErrorCode::invalid_argument,
                 "user requires username, password_hash, role and created_at_utc", "auth_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO users(username, password_hash, role, created_at_utc) VALUES (?1, ?2, ?3, ?4) "
      "RETURNING " +
      std::string(kUserColumns));
  if (!statement) {
    return statement.error();
  }
  Statement& stmt = statement.value();
  stmt.bind(1, username);
  stmt.bind(2, password_hash);
  stmt.bind(3, role);
  stmt.bind(4, created_at_utc);
  bool has_row = false;
  Status stepped = stmt.step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return Error{ErrorCode::db_error, "user insert returned no row", "auth_repo"};
  }
  return read_user(stmt);
}

Result<std::optional<UserRecord>> AuthRepo::get_user(std::int64_t id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kUserColumns + " FROM users WHERE id = ?1");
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
    return std::optional<UserRecord>{};
  }
  return std::optional<UserRecord>{read_user(statement.value())};
}

Result<std::optional<UserRecord>> AuthRepo::get_user_by_username(std::string_view username) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kUserColumns + " FROM users WHERE username = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, username);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<UserRecord>{};
  }
  return std::optional<UserRecord>{read_user(statement.value())};
}

Result<std::vector<UserRecord>> AuthRepo::list_users() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kUserColumns + " FROM users ORDER BY id ASC");
  if (!statement) {
    return statement.error();
  }
  std::vector<UserRecord> users;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    users.push_back(read_user(statement.value()));
  }
  return users;
}

Status AuthRepo::update_user_role(std::int64_t id, std::string_view role) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement = db_->prepare("UPDATE users SET role = ?2 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, id);
  statement.value().bind(2, role);
  return require_row(statement.value(), "user " + std::to_string(id));
}

Status AuthRepo::update_user_password(std::int64_t id, std::string_view password_hash) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement =
      db_->prepare("UPDATE users SET password_hash = ?2 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, id);
  statement.value().bind(2, password_hash);
  return require_row(statement.value(), "user " + std::to_string(id));
}

Status AuthRepo::set_last_login(std::int64_t id, std::string_view ts_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement =
      db_->prepare("UPDATE users SET last_login_at_utc = ?2 WHERE id = ?1 RETURNING id");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, id);
  statement.value().bind(2, ts_utc);
  return require_row(statement.value(), "user " + std::to_string(id));
}

Status AuthRepo::delete_user(std::int64_t id) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Status sessions = db_->exec("BEGIN IMMEDIATE");
  if (!sessions) {
    return sessions;
  }
  {
    Result<Statement> remove_sessions =
        db_->prepare("DELETE FROM sessions WHERE user_id = ?1");
    if (!remove_sessions) {
      (void)db_->exec("ROLLBACK");
      return Status::error(remove_sessions.error().code, remove_sessions.error().message,
                           remove_sessions.error().context);
    }
    remove_sessions.value().bind(1, id);
    bool has_row = false;
    Status stepped = remove_sessions.value().step(has_row);
    if (!stepped) {
      (void)db_->exec("ROLLBACK");
      return stepped;
    }
  }
  Status deleted = Status::success();
  {
    Result<Statement> statement = db_->prepare("DELETE FROM users WHERE id = ?1 RETURNING id");
    if (!statement) {
      (void)db_->exec("ROLLBACK");
      return Status::error(statement.error().code, statement.error().message,
                           statement.error().context);
    }
    statement.value().bind(1, id);
    deleted = require_row(statement.value(), "user " + std::to_string(id));
  }
  if (!deleted) {
    (void)db_->exec("ROLLBACK");
    return deleted;
  }
  return db_->exec("COMMIT");
}

Status AuthRepo::create_session(std::string_view token_hash, std::int64_t user_id,
                                std::string_view created_at_utc, std::string_view expires_at_utc,
                                std::string_view last_seen_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO sessions(token_hash, user_id, created_at_utc, expires_at_utc, last_seen_at_utc, "
      "revoked) VALUES (?1, ?2, ?3, ?4, ?5, 0)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, token_hash);
  stmt.bind(2, user_id);
  stmt.bind(3, created_at_utc);
  stmt.bind(4, expires_at_utc);
  stmt.bind(5, last_seen_at_utc);
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::optional<SessionRecord>> AuthRepo::get_session(std::string_view token_hash) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT s.token_hash, s.user_id, s.created_at_utc, s.expires_at_utc, s.last_seen_at_utc, "
      "s.revoked, u.username, u.role FROM sessions s JOIN users u ON u.id = s.user_id "
      "WHERE s.token_hash = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, token_hash);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<SessionRecord>{};
  }
  const Statement& row = statement.value();
  SessionRecord record;
  record.token_hash = row.column_text(0);
  record.user_id = row.column_int64(1);
  record.created_at_utc = row.column_text(2);
  record.expires_at_utc = row.column_text(3);
  record.last_seen_at_utc = row.column_text(4);
  record.revoked = row.column_int64(5) != 0;
  record.username = row.column_text(6);
  record.role = row.column_text(7);
  return std::optional<SessionRecord>{std::move(record)};
}

Status AuthRepo::touch_session(std::string_view token_hash, std::string_view last_seen_at_utc,
                               std::string_view expires_at_utc) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE sessions SET last_seen_at_utc = ?2, expires_at_utc = ?3 WHERE token_hash = ?1 "
      "RETURNING token_hash");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, token_hash);
  statement.value().bind(2, last_seen_at_utc);
  statement.value().bind(3, expires_at_utc);
  return require_row(statement.value(), "session");
}

Status AuthRepo::revoke_session(std::string_view token_hash) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  Result<Statement> statement =
      db_->prepare("UPDATE sessions SET revoked = 1 WHERE token_hash = ?1 RETURNING token_hash");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  statement.value().bind(1, token_hash);
  return require_row(statement.value(), "session");
}

Result<int> AuthRepo::revoke_user_sessions(std::int64_t user_id,
                                           std::string_view except_token_hash) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "UPDATE sessions SET revoked = 1 WHERE user_id = ?1 AND revoked = 0 "
      "AND token_hash != ?2 RETURNING token_hash");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, user_id);
  statement.value().bind(2, except_token_hash);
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

Result<std::vector<std::string>> AuthRepo::list_user_session_hashes(std::int64_t user_id,
                                                                    std::string_view now_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "SELECT token_hash FROM sessions WHERE user_id = ?1 AND revoked = 0 AND expires_at_utc > ?2 "
      "ORDER BY last_seen_at_utc ASC, created_at_utc ASC");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, user_id);
  statement.value().bind(2, now_utc);
  std::vector<std::string> hashes;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    hashes.push_back(statement.value().column_text(0));
  }
  return hashes;
}

Result<int> AuthRepo::purge_expired_sessions(std::string_view now_utc) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  Result<Statement> statement = db_->prepare(
      "DELETE FROM sessions WHERE expires_at_utc < ?1 OR revoked = 1 RETURNING token_hash");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, now_utc);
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

Status AuthRepo::insert_audit(const AuditRecord& record) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "auth_repo");
  }
  if (record.ts_utc.empty() || record.actor.empty() || record.action.empty()) {
    return Status::error(ErrorCode::invalid_argument,
                         "audit record requires ts_utc, actor and action", "auth_repo");
  }
  Result<Statement> statement = db_->prepare(
      "INSERT INTO audit_log(ts_utc, actor, action, detail_json, remote_addr) "
      "VALUES (?1, ?2, ?3, ?4, ?5)");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, record.ts_utc);
  stmt.bind(2, record.actor);
  stmt.bind(3, record.action);
  if (record.detail_json.has_value() && !record.detail_json->empty()) {
    stmt.bind(4, std::string_view(*record.detail_json));
  } else {
    stmt.bind_null(4);
  }
  if (record.remote_addr.has_value() && !record.remote_addr->empty()) {
    stmt.bind(5, std::string_view(*record.remote_addr));
  } else {
    stmt.bind_null(5);
  }
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::vector<AuditRecord>> AuthRepo::list_audit(std::size_t limit) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "auth_repo"};
  }
  const std::int64_t bound_limit = static_cast<std::int64_t>(limit == 0 ? 1 : limit);
  Result<Statement> statement = db_->prepare(
      "SELECT id, ts_utc, actor, action, detail_json, remote_addr FROM audit_log "
      "ORDER BY id DESC LIMIT ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, bound_limit);
  std::vector<AuditRecord> records;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    AuditRecord record;
    record.id = statement.value().column_int64(0);
    record.ts_utc = statement.value().column_text(1);
    record.actor = statement.value().column_text(2);
    record.action = statement.value().column_text(3);
    record.detail_json = read_optional_text(statement.value(), 4);
    record.remote_addr = read_optional_text(statement.value(), 5);
    records.push_back(std::move(record));
  }
  return records;
}

}  // namespace sentinel::store
