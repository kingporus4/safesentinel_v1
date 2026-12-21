#include "store/sqlite.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <stdexcept>
#include <utility>

#include <sqlite3.h>

namespace sentinel::store {
namespace {

std::string sqlite_message(sqlite3* db) {
  if (db == nullptr) {
    return "SQLite handle is not available";
  }
  const char* message = sqlite3_errmsg(db);
  return message != nullptr ? std::string(message) : std::string("unknown SQLite error");
}

Status not_open_status(std::string_view operation) {
  return Status::error(ErrorCode::db_error, "database connection is not open", std::string(operation));
}

std::string to_lower_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return value;
}

}  // namespace

Statement::~Statement() {
  if (stmt_ != nullptr) {
    sqlite3_finalize(stmt_);
  }
}

Statement::Statement(Statement&& other) noexcept
    : db_(std::exchange(other.db_, nullptr)), stmt_(std::exchange(other.stmt_, nullptr)) {}

Statement& Statement::operator=(Statement&& other) noexcept {
  if (this != &other) {
    if (stmt_ != nullptr) {
      sqlite3_finalize(stmt_);
    }
    db_ = std::exchange(other.db_, nullptr);
    stmt_ = std::exchange(other.stmt_, nullptr);
  }
  return *this;
}

void Statement::bind(int index, std::int64_t value) {
  if (index <= 0) {
    throw std::invalid_argument("SQLite parameter index must be >= 1");
  }
  const int rc = sqlite3_bind_int64(stmt_, index, value);
  if (rc != SQLITE_OK) {
    throw std::runtime_error("sqlite3_bind_int64 failed: " + sqlite_message(db_));
  }
}

void Statement::bind(int index, double value) {
  if (index <= 0) {
    throw std::invalid_argument("SQLite parameter index must be >= 1");
  }
  const int rc = sqlite3_bind_double(stmt_, index, value);
  if (rc != SQLITE_OK) {
    throw std::runtime_error("sqlite3_bind_double failed: " + sqlite_message(db_));
  }
}

void Statement::bind(int index, std::string_view value) {
  if (index <= 0) {
    throw std::invalid_argument("SQLite parameter index must be >= 1");
  }
  const int rc = sqlite3_bind_text(stmt_, index, value.data(), static_cast<int>(value.size()),
                                  SQLITE_TRANSIENT);
  if (rc != SQLITE_OK) {
    throw std::runtime_error("sqlite3_bind_text failed: " + sqlite_message(db_));
  }
}

void Statement::bind(int index, const char* value) {
  if (value == nullptr) {
    bind_null(index);
    return;
  }
  bind(index, std::string_view(value));
}

void Statement::bind(int index, bool value) { bind(index, static_cast<std::int64_t>(value ? 1 : 0)); }

void Statement::bind_null(int index) {
  if (index <= 0) {
    throw std::invalid_argument("SQLite parameter index must be >= 1");
  }
  const int rc = sqlite3_bind_null(stmt_, index);
  if (rc != SQLITE_OK) {
    throw std::runtime_error("sqlite3_bind_null failed: " + sqlite_message(db_));
  }
}

Status Statement::reset() {
  if (stmt_ == nullptr) {
    return Status::error(ErrorCode::internal_error, "statement is not prepared", "reset");
  }
  const int rc = sqlite3_reset(stmt_);
  sqlite3_clear_bindings(stmt_);
  if (rc != SQLITE_OK) {
    return Status::error(ErrorCode::db_error, sqlite_message(db_), sqlite3_errstr(rc));
  }
  return Status::success();
}

Status Statement::step(bool& has_row) {
  has_row = false;
  if (stmt_ == nullptr) {
    return Status::error(ErrorCode::internal_error, "statement is not prepared", "step");
  }
  const int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW) {
    has_row = true;
    return Status::success();
  }
  if (rc == SQLITE_DONE) {
    return Status::success();
  }
  return Status::error(ErrorCode::db_error, sqlite_message(db_), sqlite3_errstr(rc));
}

void Statement::ensure_column(int column) const {
  if (stmt_ == nullptr) {
    throw std::logic_error("statement is not prepared");
  }
  const int count = sqlite3_column_count(stmt_);
  if (column < 0 || column >= count) {
    throw std::out_of_range("SQLite column index out of range: " + std::to_string(column));
  }
}

int Statement::column_count() const {
  if (stmt_ == nullptr) {
    return 0;
  }
  return sqlite3_column_count(stmt_);
}

bool Statement::column_is_null(int column) const {
  ensure_column(column);
  return sqlite3_column_type(stmt_, column) == SQLITE_NULL;
}

std::int64_t Statement::column_int64(int column) const {
  ensure_column(column);
  return sqlite3_column_int64(stmt_, column);
}

double Statement::column_double(int column) const {
  ensure_column(column);
  return sqlite3_column_double(stmt_, column);
}

std::string Statement::column_text(int column) const {
  ensure_column(column);
  const unsigned char* text = sqlite3_column_text(stmt_, column);
  if (text == nullptr) {
    return {};
  }
  const int bytes = sqlite3_column_bytes(stmt_, column);
  if (bytes <= 0) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(text), static_cast<std::size_t>(bytes));
}

bool Statement::column_bool(int column) const {
  ensure_column(column);
  return sqlite3_column_int64(stmt_, column) != 0;
}

Database::~Database() {
  if (db_ != nullptr) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
}

Database::Database(Database&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}

Database& Database::operator=(Database&& other) noexcept {
  if (this != &other) {
    if (db_ != nullptr) {
      sqlite3_close(db_);
    }
    db_ = std::exchange(other.db_, nullptr);
  }
  return *this;
}

Result<Database> Database::open(const std::filesystem::path& file, const SqliteOptions& options) {
  if (options.busy_timeout_ms < 0) {
    return Error{ErrorCode::invalid_argument, "busy_timeout_ms must not be negative", "sqlite open"};
  }
  if (options.wal_autocheckpoint_pages < 0) {
    return Error{ErrorCode::invalid_argument, "wal_autocheckpoint_pages must not be negative",
                 "sqlite open"};
  }
  const std::string path = file.string();
  if (path.empty()) {
    return Error{ErrorCode::invalid_argument, "database path must not be empty", "sqlite open"};
  }

  const int flags = options.read_only ? SQLITE_OPEN_READONLY
                                      : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  sqlite3* raw = nullptr;
  const int rc = sqlite3_open_v2(path.c_str(), &raw, flags | SQLITE_OPEN_FULLMUTEX, nullptr);
  if (rc != SQLITE_OK) {
    const std::string message = raw != nullptr ? sqlite_message(raw) : "out of memory";
    if (raw != nullptr) {
      sqlite3_close(raw);
    }
    return Error{ErrorCode::db_error, message, "sqlite open " + path};
  }
  Database database(raw);

  const std::int64_t clamped_busy =
      std::min<std::int64_t>(options.busy_timeout_ms, std::numeric_limits<int>::max());
  if (sqlite3_busy_timeout(raw, static_cast<int>(clamped_busy)) != SQLITE_OK) {
    return Error{ErrorCode::db_error, sqlite_message(raw), "sqlite busy_timeout"};
  }

  Status foreign = database.exec(options.foreign_keys ? "PRAGMA foreign_keys = ON"
                                                     : "PRAGMA foreign_keys = OFF");
  if (!foreign) {
    return foreign.error();
  }

  if (!options.read_only) {
    if (options.enable_wal) {
      Result<Statement> mode_statement = database.prepare("PRAGMA journal_mode = WAL");
      if (!mode_statement) {
        return mode_statement.error();
      }
      bool has_row = false;
      Status stepped = mode_statement.value().step(has_row);
      if (!stepped) {
        return stepped.error();
      }
      const std::string mode =
          has_row ? mode_statement.value().column_text(0) : std::string{};
      const std::string actual = to_lower_ascii(mode);
      const bool memory_db = path == ":memory:";
      if (actual != "wal" && !memory_db) {
        return Error{ErrorCode::db_error,
                     "could not enable WAL journal mode (got '" + mode + "')",
                     "sqlite open " + path};
      }
    }
    if (options.synchronous_normal) {
      Status sync = database.exec("PRAGMA synchronous = NORMAL");
      if (!sync) {
        return sync.error();
      }
    }
    const std::int64_t clamped_checkpoint = std::min<std::int64_t>(
        options.wal_autocheckpoint_pages, std::numeric_limits<int>::max());
    Status checkpoint = database.exec("PRAGMA wal_autocheckpoint = " +
                                      std::to_string(clamped_checkpoint));
    if (!checkpoint) {
      return checkpoint.error();
    }
  }

  return database;
}

Status Database::close() {
  if (db_ == nullptr) {
    return Status::success();
  }
  const int rc = sqlite3_close(db_);
  if (rc != SQLITE_OK) {
    return Status::error(ErrorCode::db_error, sqlite_message(db_), sqlite3_errstr(rc));
  }
  db_ = nullptr;
  return Status::success();
}

Status Database::exec(std::string_view sql) const {
  if (db_ == nullptr) {
    return not_open_status("exec");
  }
  const std::string owned(sql);
  char* error_message = nullptr;
  const int rc = sqlite3_exec(db_, owned.c_str(), nullptr, nullptr, &error_message);
  if (rc != SQLITE_OK) {
    std::string message =
        error_message != nullptr ? std::string(error_message) : sqlite_message(db_);
    if (error_message != nullptr) {
      sqlite3_free(error_message);
    }
    return Status::error(ErrorCode::db_error, std::move(message), sqlite3_errstr(rc));
  }
  return Status::success();
}

Result<Statement> Database::prepare(std::string_view sql) const {
  if (db_ == nullptr) {
    return Error{ErrorCode::db_error, "database connection is not open", "prepare"};
  }
  const std::string owned(sql);
  sqlite3_stmt* raw = nullptr;
  const int rc = sqlite3_prepare_v2(db_, owned.c_str(), static_cast<int>(owned.size() + 1), &raw,
                                    nullptr);
  if (rc != SQLITE_OK) {
    return Error{ErrorCode::db_error, sqlite_message(db_), sqlite3_errstr(rc)};
  }
  if (raw == nullptr) {
    return Error{ErrorCode::invalid_argument, "SQL text contains no statement", "prepare"};
  }
  return Statement(db_, raw);
}

Result<std::string> Database::pragma(std::string_view name) const {
  const bool valid = !name.empty() && std::all_of(name.begin(), name.end(), [](unsigned char c) {
    return std::isalnum(c) != 0 || c == '_' || c == ' ';
  });
  if (!valid) {
    return Error{ErrorCode::invalid_argument, "pragma name must be a plain identifier",
                 std::string(name)};
  }
  Result<Statement> statement = prepare("PRAGMA " + std::string(name));
  if (!statement) {
    return statement.error();
  }
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row || statement.value().column_count() == 0) {
    return std::string{};
  }
  return statement.value().column_text(0);
}

Status Database::quick_check() const {
  Result<Statement> statement = prepare("PRAGMA quick_check");
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message, "quick_check");
  }
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped;
  }
  if (!has_row) {
    return Status::error(ErrorCode::db_error, "PRAGMA quick_check returned no rows", "quick_check");
  }
  const std::string verdict = statement.value().column_text(0);
  if (verdict != "ok") {
    return Status::error(ErrorCode::db_error, "database integrity check failed: " + verdict,
                         "quick_check");
  }
  return Status::success();
}

std::int64_t Database::last_insert_rowid() const {
  return db_ != nullptr ? sqlite3_last_insert_rowid(db_) : 0;
}

Status Database::backup_to(const std::filesystem::path& destination) const {
  if (db_ == nullptr) {
    return not_open_status("backup_to");
  }
  if (destination.empty()) {
    return Status::error(ErrorCode::invalid_argument, "backup destination is empty", "backup_to");
  }
  std::error_code ec;
  const std::filesystem::path parent = destination.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      return Status::error(ErrorCode::io_error,
                           "cannot create backup directory: " + ec.message(), "backup_to");
    }
  }
  sqlite3* dest = nullptr;
  const int open_rc = sqlite3_open(destination.string().c_str(), &dest);
  if (open_rc != SQLITE_OK) {
    const std::string message = dest != nullptr ? sqlite_message(dest) : sqlite3_errstr(open_rc);
    if (dest != nullptr) {
      sqlite3_close(dest);
    }
    return Status::error(ErrorCode::db_error, "cannot open backup destination: " + message,
                         "backup_to");
  }
  sqlite3_backup* backup = sqlite3_backup_init(dest, "main", db_, "main");
  if (backup == nullptr) {
    const std::string message = sqlite_message(dest);
    sqlite3_close(dest);
    return Status::error(ErrorCode::db_error, "cannot start backup: " + message, "backup_to");
  }
  int rc = sqlite3_backup_step(backup, -1);
  if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) {
    (void)sqlite3_sleep(250);
    rc = sqlite3_backup_step(backup, -1);
  }
  const int finish_rc = sqlite3_backup_finish(backup);
  const std::string dest_message = sqlite_message(dest);
  sqlite3_close(dest);
  if (rc != SQLITE_DONE || finish_rc != SQLITE_OK) {
    return Status::error(ErrorCode::db_error,
                         "backup failed: " +
                             (dest_message.empty() ? std::string(sqlite3_errstr(rc)) : dest_message),
                         "backup_to");
  }
  return Status::success();
}

int Database::changes() const { return db_ != nullptr ? sqlite3_changes(db_) : 0; }

}  // namespace sentinel::store
