#include "store/system_event_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <random>
#include <string>

#include "store/migrations.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::Database;
using sentinel::store::migrate;
using sentinel::store::SystemEventRecord;
using sentinel::store::SystemEventRepo;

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

Database open_migrated(const TempDbPath& path) {
  auto opened = Database::open(path.path());
  if (!opened) {
    ADD_FAILURE() << "open failed: " << opened.error().describe();
    return Database{};
  }
  auto migrated = migrate(opened.value());
  if (!migrated) {
    ADD_FAILURE() << "migrate failed: " << migrated.error().describe();
  }
  return std::move(opened.value());
}

SystemEventRecord make_record(std::string ts, std::string level, std::string code) {
  SystemEventRecord record;
  record.ts_utc = std::move(ts);
  record.level = std::move(level);
  record.component = "evidence";
  record.code = std::move(code);
  record.message = "message for " + record.code;
  return record;
}

}  // namespace

TEST(SystemEventRepoTest, InsertsAndListsMostRecentFirst) {
  TempDbPath db_path("system_events");
  Database db = open_migrated(db_path);
  SystemEventRepo repo(db);

  SystemEventRecord first = make_record("2026-12-20T21:00:00.000Z", "warn", "disk_warn");
  first.detail_json = R"({"ratio":0.81})";
  ASSERT_TRUE(repo.insert(first).ok());
  ASSERT_TRUE(
      repo.insert(make_record("2026-12-20T21:30:00.000Z", "critical", "disk_critical")).ok());
  SystemEventRecord third = make_record("2026-12-20T22:00:00.000Z", "info", "closed_by_restart");
  third.detail_json = R"({"count":2})";
  ASSERT_TRUE(repo.insert(third).ok());

  const auto recent = repo.list_recent(2);
  ASSERT_TRUE(recent.ok()) << recent.error().describe();
  ASSERT_EQ(recent.value().size(), 2U);
  EXPECT_EQ(recent.value()[0].code, "closed_by_restart");
  EXPECT_EQ(recent.value()[0].level, "info");
  EXPECT_EQ(recent.value()[0].detail_json, R"({"count":2})");
  EXPECT_EQ(recent.value()[1].code, "disk_critical");
  EXPECT_FALSE(recent.value()[1].detail_json.has_value());

  const auto all = repo.list_recent(10);
  ASSERT_TRUE(all.ok());
  ASSERT_EQ(all.value().size(), 3U);
  EXPECT_EQ(all.value()[2].code, "disk_warn");
  EXPECT_EQ(all.value()[2].component, "evidence");
  EXPECT_EQ(all.value()[2].ts_utc, "2026-12-20T21:00:00.000Z");
}

TEST(SystemEventRepoTest, ValidatesInputAndClosedDatabase) {
  TempDbPath db_path("system_events_invalid");
  Database db = open_migrated(db_path);
  SystemEventRepo repo(db);

  SystemEventRecord invalid = make_record("", "info", "code");
  const auto result = repo.insert(invalid);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, ErrorCode::invalid_argument);

  Database closed;
  SystemEventRepo closed_repo(closed);
  EXPECT_EQ(closed_repo.insert(make_record("t", "info", "code")).error().code,
            ErrorCode::db_error);
  EXPECT_EQ(closed_repo.list_recent().error().code, ErrorCode::db_error);
}
