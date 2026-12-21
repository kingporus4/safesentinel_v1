#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "core/result.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace sentinel::store {

using core::Error;
using core::ErrorCode;
using core::Result;
using core::Status;

// Connection settings for the SQLite database (SYSTEM_ARCHITECTURE_AND_PLAN
// Section 7.4 / 8): WAL, foreign keys ON, busy_timeout=5000, synchronous=NORMAL,
// wal_autocheckpoint=1000.
struct SqliteOptions {
  bool read_only = false;
  std::int64_t busy_timeout_ms = 5000;
  bool foreign_keys = true;
  bool enable_wal = true;  // ignored for read-only connections
  std::int64_t wal_autocheckpoint_pages = 1000;  // ignored for read-only connections
  bool synchronous_normal = true;  // ignored for read-only connections
};

class Database;

// RAII prepared statement. The Statement must not be used after its Database is
// closed or destroyed.
class Statement {
 public:
  Statement() = default;
  ~Statement();

  Statement(Statement&& other) noexcept;
  Statement& operator=(Statement&& other) noexcept;
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

  // Positional parameter binding (1-based). Throws std::invalid_argument for an
  // out-of-range index and std::runtime_error if SQLite rejects the binding.
  void bind(int index, std::int64_t value);
  void bind(int index, double value);
  void bind(int index, std::string_view value);
  void bind(int index, const char* value);  // nullptr binds SQL NULL
  void bind(int index, bool value);
  void bind_null(int index);

  // Clears bindings and resets the cursor so the statement can be re-executed.
  Status reset();

  // Advances to the next row. On success has_row is true when a row is
  // available and false when execution is complete. Errors (constraint
  // violations, SQLITE_BUSY, ...) are reported through the returned Status.
  Status step(bool& has_row);

  [[nodiscard]] int column_count() const;
  [[nodiscard]] bool column_is_null(int column) const;
  [[nodiscard]] std::int64_t column_int64(int column) const;
  [[nodiscard]] double column_double(int column) const;
  [[nodiscard]] std::string column_text(int column) const;
  [[nodiscard]] bool column_bool(int column) const;

 private:
  friend class Database;
  Statement(sqlite3* db, sqlite3_stmt* stmt) noexcept : db_(db), stmt_(stmt) {}

  void ensure_column(int column) const;

  sqlite3* db_ = nullptr;
  sqlite3_stmt* stmt_ = nullptr;
};

// Move-only RAII wrapper around a sqlite3 connection.
class Database {
 public:
  Database() = default;
  ~Database();

  Database(Database&& other) noexcept;
  Database& operator=(Database&& other) noexcept;
  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;

  // Opens (or creates, unless read_only) the database file and applies the
  // connection pragmas. Fails if WAL cannot be enabled on a file-backed DB.
  static Result<Database> open(const std::filesystem::path& file, const SqliteOptions& options = {});

  // Closes the connection. Statements must be finalized first; a busy close
  // returns db_error and leaves the handle open.
  Status close();

  // Executes one or more SQL statements (no parameter binding).
  Status exec(std::string_view sql) const;

  // Prepares a single statement. Returns invalid_argument when the SQL text
  // contains no statement.
  Result<Statement> prepare(std::string_view sql) const;

  // Reads a single-value PRAGMA, e.g. pragma("journal_mode"). The name must be
  // a plain identifier (letters, digits, underscore).
  Result<std::string> pragma(std::string_view name) const;

  // Runs PRAGMA quick_check and succeeds only when SQLite reports "ok".
  Status quick_check() const;

  // Online backup of the main database into `destination` using the SQLite
  // backup API (consistent snapshot while WAL connections keep running).
  Status backup_to(const std::filesystem::path& destination) const;

  [[nodiscard]] bool is_open() const noexcept { return db_ != nullptr; }
  [[nodiscard]] sqlite3* handle() const noexcept { return db_; }
  [[nodiscard]] std::int64_t last_insert_rowid() const;
  [[nodiscard]] int changes() const;

 private:
  explicit Database(sqlite3* db) noexcept : db_(db) {}

  sqlite3* db_ = nullptr;
};

}  // namespace sentinel::store
