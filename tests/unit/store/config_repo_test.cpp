#include "store/config_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <random>
#include <string>

#include "store/config_repo.hpp"
#include "store/migrations.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::ConfigRepo;
using sentinel::store::ConfigVersionRecord;
using sentinel::store::Database;
using sentinel::store::migrate;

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

ConfigVersionRecord history_row(int version, std::string config_json) {
  ConfigVersionRecord record;
  record.version = version;
  record.applied_at_utc = "2026-01-01T00:0" + std::to_string(version) + ":00.000Z";
  record.actor = "admin";
  record.source = version == 1 ? "file" : "ui";
  record.config_json = std::move(config_json);
  return record;
}

}  // namespace

TEST(ConfigRepoTest, StoresAndReadsVersionedHistory) {
  TempDbPath db_path("config_history");
  Database db = open_migrated(db_path);
  ConfigRepo repo(db);
  EXPECT_EQ(repo.latest_version().value(), 0);
  EXPECT_TRUE(repo.list_history().value().empty());

  ConfigVersionRecord first = history_row(1, R"({"schema_version":"1.0","v":1})");
  first.note = "initial";
  ASSERT_TRUE(repo.insert_history(first).ok());
  ASSERT_TRUE(repo.insert_history(history_row(2, R"({"schema_version":"1.0","v":2})")).ok());
  EXPECT_EQ(repo.latest_version().value(), 2);

  const auto latest = repo.get_history(2);
  ASSERT_TRUE(latest.ok() && latest.value().has_value());
  EXPECT_EQ(latest.value()->config_json, R"({"schema_version":"1.0","v":2})");
  EXPECT_FALSE(latest.value()->note.has_value());
  const auto first_fetched = repo.get_history(1);
  ASSERT_TRUE(first_fetched.ok() && first_fetched.value().has_value());
  EXPECT_EQ(first_fetched.value()->note, "initial");
  EXPECT_EQ(first_fetched.value()->source, "file");
  EXPECT_EQ(first_fetched.value()->actor, "admin");
  EXPECT_FALSE(repo.get_history(99).value().has_value());

  // History list is newest first and omits the config payload.
  const auto listed = repo.list_history(10);
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 2U);
  EXPECT_EQ(listed.value()[0].version, 2);
  EXPECT_EQ(listed.value()[1].version, 1);
  EXPECT_TRUE(listed.value()[0].config_json.empty());
  EXPECT_EQ(listed.value()[1].note, "initial");
  EXPECT_EQ(repo.list_history(1).value().size(), 1U);

  // Duplicate versions and invalid rows are rejected.
  EXPECT_EQ(repo.insert_history(history_row(2, "{}")).error().code, ErrorCode::db_error);
  ConfigVersionRecord invalid = history_row(3, "");
  EXPECT_EQ(repo.insert_history(invalid).error().code, ErrorCode::invalid_argument);
}

TEST(ConfigRepoTest, StoresSettingsAndBacksUpOnline) {
  TempDbPath db_path("config_settings");
  TempDbPath backup_path("config_backup");
  Database db = open_migrated(db_path);
  ConfigRepo repo(db);

  EXPECT_FALSE(repo.get_setting("config_version").value().has_value());
  ASSERT_TRUE(repo.set_setting("config_version", "3", "2026-01-01T00:00:00.000Z").ok());
  EXPECT_EQ(repo.get_setting("config_version").value(), "3");
  ASSERT_TRUE(repo.set_setting("config_version", "4", "2026-01-01T00:01:00.000Z").ok());
  EXPECT_EQ(repo.get_setting("config_version").value(), "4");
  ASSERT_TRUE(repo.insert_history(history_row(4, R"({"v":4})")).ok());

  ASSERT_TRUE(db.backup_to(backup_path.path()).ok());
  auto opened = Database::open(backup_path.path());
  ASSERT_TRUE(opened.ok()) << opened.error().describe();
  ConfigRepo backup_repo(opened.value());
  EXPECT_EQ(backup_repo.latest_version().value(), 4);
  const auto restored = backup_repo.get_history(4);
  ASSERT_TRUE(restored.ok() && restored.value().has_value());
  EXPECT_EQ(restored.value()->config_json, R"({"v":4})");
  EXPECT_EQ(backup_repo.get_setting("config_version").value(), "4");
  (void)opened.value().close();

  Database closed;
  ConfigRepo closed_repo(closed);
  EXPECT_EQ(closed_repo.latest_version().error().code, ErrorCode::db_error);
  EXPECT_EQ(closed_repo.get_setting("k").error().code, ErrorCode::db_error);
  EXPECT_EQ(closed.backup_to(backup_path.path()).error().code, ErrorCode::db_error);
}
