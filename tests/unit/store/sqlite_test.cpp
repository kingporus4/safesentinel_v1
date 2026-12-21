#include "store/sqlite.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "core/time.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::Database;
using sentinel::store::SqliteOptions;

class TempDbPath {
 public:
  explicit TempDbPath(const std::string& tag) {
    std::random_device device;
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() / ("sentinel_" + tag + "_" +
                                                      std::to_string(stamp) + "_" +
                                                      std::to_string(device()) + ".db");
  }
  ~TempDbPath() {
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
      std::filesystem::remove(path_.string() + suffix, ec);
    }
  }
  TempDbPath(const TempDbPath&) = delete;
  TempDbPath& operator=(const TempDbPath&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace

TEST(SqliteTest, OpensAndAppliesLockedPragmas) {
  TempDbPath db_file("sqlite_open");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database& db = opened.value();
  EXPECT_TRUE(db.is_open());
  EXPECT_TRUE(std::filesystem::exists(db_file.path()));

  auto mode = db.pragma("journal_mode");
  ASSERT_TRUE(mode.ok()) << mode.error().describe();
  EXPECT_EQ(mode.value(), "wal");

  auto foreign_keys = db.pragma("foreign_keys");
  ASSERT_TRUE(foreign_keys.ok());
  EXPECT_EQ(foreign_keys.value(), "1");

  auto synchronous = db.pragma("synchronous");
  ASSERT_TRUE(synchronous.ok());
  EXPECT_EQ(synchronous.value(), "1");  // NORMAL

  auto busy_timeout = db.pragma("busy_timeout");
  ASSERT_TRUE(busy_timeout.ok());
  EXPECT_EQ(busy_timeout.value(), "5000");

  auto autocheckpoint = db.pragma("wal_autocheckpoint");
  ASSERT_TRUE(autocheckpoint.ok());
  EXPECT_EQ(autocheckpoint.value(), "1000");

  EXPECT_TRUE(db.quick_check().ok());
}

TEST(SqliteTest, StatementRoundTripsValuesAndNulls) {
  TempDbPath db_file("sqlite_crud");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  Database& db = opened.value();

  ASSERT_TRUE(db
                  .exec("CREATE TABLE items ("
                        "id INTEGER PRIMARY KEY, name TEXT NOT NULL, score REAL, "
                        "active INTEGER NOT NULL, note TEXT)")
                  .ok());

  auto insert = db.prepare("INSERT INTO items(name, score, active, note) VALUES (?1, ?2, ?3, ?4)");
  ASSERT_TRUE(insert.ok()) << insert.error().describe();
  insert.value().bind(1, std::string_view("alpha"));
  insert.value().bind(2, 1.5);
  insert.value().bind(3, true);
  insert.value().bind_null(4);
  bool has_row = false;
  ASSERT_TRUE(insert.value().step(has_row).ok());
  EXPECT_FALSE(has_row);
  EXPECT_EQ(db.last_insert_rowid(), 1);
  EXPECT_EQ(db.changes(), 1);

  ASSERT_TRUE(insert.value().reset().ok());
  insert.value().bind(1, "beta");
  insert.value().bind(2, -2.25);
  insert.value().bind(3, false);
  insert.value().bind(4, std::string_view("second"));
  ASSERT_TRUE(insert.value().step(has_row).ok());
  EXPECT_EQ(db.last_insert_rowid(), 2);

  auto select = db.prepare("SELECT id, name, score, active, note FROM items ORDER BY id");
  ASSERT_TRUE(select.ok()) << select.error().describe();
  EXPECT_EQ(select.value().column_count(), 5);

  bool row = false;
  ASSERT_TRUE(select.value().step(row).ok());
  ASSERT_TRUE(row);
  EXPECT_EQ(select.value().column_int64(0), 1);
  EXPECT_EQ(select.value().column_text(1), "alpha");
  EXPECT_DOUBLE_EQ(select.value().column_double(2), 1.5);
  EXPECT_TRUE(select.value().column_bool(3));
  EXPECT_TRUE(select.value().column_is_null(4));

  ASSERT_TRUE(select.value().step(row).ok());
  ASSERT_TRUE(row);
  EXPECT_EQ(select.value().column_int64(0), 2);
  EXPECT_EQ(select.value().column_text(1), "beta");
  EXPECT_DOUBLE_EQ(select.value().column_double(2), -2.25);
  EXPECT_FALSE(select.value().column_bool(3));
  EXPECT_FALSE(select.value().column_is_null(4));
  EXPECT_EQ(select.value().column_text(4), "second");

  ASSERT_TRUE(select.value().step(row).ok());
  EXPECT_FALSE(row);
}

TEST(SqliteTest, ReportsExecPrepareAndPragmaErrors) {
  TempDbPath db_file("sqlite_errors");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();

  const auto bad_exec = db.exec("CREAT TABLE nope (id INTEGER)");
  EXPECT_FALSE(bad_exec.ok());
  EXPECT_EQ(bad_exec.error().code, ErrorCode::db_error);

  const auto bad_prepare = db.prepare("SELECT FROM WHERE");
  EXPECT_FALSE(bad_prepare.ok());
  EXPECT_EQ(bad_prepare.error().code, ErrorCode::db_error);

  const auto empty_prepare = db.prepare("   -- nothing here");
  EXPECT_FALSE(empty_prepare.ok());
  EXPECT_EQ(empty_prepare.error().code, ErrorCode::invalid_argument);

  const auto bad_pragma = db.pragma("journal_mode; DROP TABLE x");
  EXPECT_FALSE(bad_pragma.ok());
  EXPECT_EQ(bad_pragma.error().code, ErrorCode::invalid_argument);
}

TEST(SqliteTest, StatementMisuseThrowsForProgrammingErrors) {
  TempDbPath db_file("sqlite_misuse");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());
  Database& db = opened.value();

  auto statement = db.prepare("SELECT 1");
  ASSERT_TRUE(statement.ok());
  EXPECT_THROW(statement.value().bind(0, std::int64_t{1}), std::invalid_argument);
  EXPECT_THROW(statement.value().bind(5, std::string_view("x")), std::runtime_error);

  bool row = false;
  ASSERT_TRUE(statement.value().step(row).ok());
  ASSERT_TRUE(row);
  EXPECT_THROW(static_cast<void>(statement.value().column_text(3)), std::out_of_range);
}

TEST(SqliteTest, ClosedDatabaseReportsErrors) {
  Database db;
  EXPECT_FALSE(db.is_open());
  EXPECT_EQ(db.last_insert_rowid(), 0);
  EXPECT_EQ(db.changes(), 0);
  EXPECT_TRUE(db.close().ok());

  const auto exec = db.exec("SELECT 1");
  EXPECT_FALSE(exec.ok());
  EXPECT_EQ(exec.error().code, ErrorCode::db_error);

  const auto prepare = db.prepare("SELECT 1");
  EXPECT_FALSE(prepare.ok());
  EXPECT_EQ(prepare.error().code, ErrorCode::db_error);

  const auto check = db.quick_check();
  EXPECT_FALSE(check.ok());
  EXPECT_EQ(check.error().code, ErrorCode::db_error);
}

TEST(SqliteTest, ReadOnlyConnectionReadsButRejectsWrites) {
  TempDbPath db_file("sqlite_ro");
  {
    auto opened = Database::open(db_file.path());
    ASSERT_TRUE(opened.ok());
    ASSERT_TRUE(opened.value().exec("CREATE TABLE t(v TEXT)").ok());
    ASSERT_TRUE(opened.value().exec("INSERT INTO t(v) VALUES ('kept')").ok());
  }

  SqliteOptions options;
  options.read_only = true;
  auto reader = Database::open(db_file.path(), options);
  ASSERT_TRUE(reader.ok()) << reader.error().describe();

  auto select = reader.value().prepare("SELECT v FROM t");
  ASSERT_TRUE(select.ok()) << select.error().describe();
  bool row = false;
  ASSERT_TRUE(select.value().step(row).ok());
  ASSERT_TRUE(row);
  EXPECT_EQ(select.value().column_text(0), "kept");

  const auto write = reader.value().exec("INSERT INTO t(v) VALUES ('nope')");
  EXPECT_FALSE(write.ok());
  EXPECT_EQ(write.error().code, ErrorCode::db_error);
}

TEST(SqliteTest, ReadOnlyOpenOfMissingFileFails) {
  TempDbPath db_file("sqlite_ro_missing");
  SqliteOptions options;
  options.read_only = true;
  auto reader = Database::open(db_file.path(), options);
  EXPECT_FALSE(reader.ok());
  EXPECT_EQ(reader.error().code, ErrorCode::db_error);
  EXPECT_FALSE(std::filesystem::exists(db_file.path()));
}

TEST(SqliteTest, BusyTimeoutReportsLockedDatabase) {
  TempDbPath db_file("sqlite_busy");
  auto setup = Database::open(db_file.path());
  ASSERT_TRUE(setup.ok());
  ASSERT_TRUE(setup.value().exec("CREATE TABLE t(v INTEGER)").ok());

  SqliteOptions impatient;
  impatient.busy_timeout_ms = 50;
  auto second = Database::open(db_file.path(), impatient);
  ASSERT_TRUE(second.ok());

  ASSERT_TRUE(setup.value().exec("BEGIN IMMEDIATE").ok());
  const auto blocked = second.value().exec("INSERT INTO t(v) VALUES (1)");
  EXPECT_FALSE(blocked.ok());
  EXPECT_EQ(blocked.error().code, ErrorCode::db_error);
  EXPECT_NE(blocked.error().message.find("locked"), std::string::npos) << blocked.error().describe();
  ASSERT_TRUE(setup.value().exec("ROLLBACK").ok());

  EXPECT_TRUE(second.value().exec("INSERT INTO t(v) VALUES (1)").ok());
}

TEST(SqliteTest, MoveTransfersOwnership) {
  TempDbPath db_file("sqlite_move");
  auto opened = Database::open(db_file.path());
  ASSERT_TRUE(opened.ok());

  Database first = std::move(opened.value());
  EXPECT_TRUE(first.is_open());
  EXPECT_FALSE(opened.value().is_open());

  Database second;
  second = std::move(first);
  EXPECT_TRUE(second.is_open());
  EXPECT_FALSE(first.is_open());
  ASSERT_TRUE(second.exec("CREATE TABLE moved(id INTEGER)").ok());

  EXPECT_TRUE(second.close().ok());
  EXPECT_FALSE(second.is_open());
}

TEST(SqliteTest, RejectsInvalidOptions) {
  TempDbPath db_file("sqlite_options");

  SqliteOptions negative_timeout;
  negative_timeout.busy_timeout_ms = -1;
  const auto bad_timeout = Database::open(db_file.path(), negative_timeout);
  EXPECT_FALSE(bad_timeout.ok());
  EXPECT_EQ(bad_timeout.error().code, ErrorCode::invalid_argument);

  SqliteOptions negative_checkpoint;
  negative_checkpoint.wal_autocheckpoint_pages = -1;
  const auto bad_checkpoint = Database::open(db_file.path(), negative_checkpoint);
  EXPECT_FALSE(bad_checkpoint.ok());
  EXPECT_EQ(bad_checkpoint.error().code, ErrorCode::invalid_argument);

  const auto empty_path = Database::open(std::filesystem::path{});
  EXPECT_FALSE(empty_path.ok());
  EXPECT_EQ(empty_path.error().code, ErrorCode::invalid_argument);
}
