#include "store/auth_repo.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>

#include "store/migrations.hpp"

namespace {

using sentinel::core::ErrorCode;
using sentinel::store::AuditRecord;
using sentinel::store::AuthRepo;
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

constexpr const char* kHashA = "$argon2id$v=19$m=65536,t=3,p=1$c2FsdA$aGFzaA";
constexpr const char* kHashB = "$argon2id$v=19$m=65536,t=3,p=1$c2FsdA$aGFzaDI";

}  // namespace

TEST(AuthRepoTest, CreatesListsAndUpdatesUsers) {
  TempDbPath db_path("auth_users");
  Database db = open_migrated(db_path);
  AuthRepo repo(db);
  EXPECT_EQ(repo.count_users().value(), 0);
  EXPECT_EQ(repo.count_admins().value(), 0);

  const auto admin =
      repo.create_user("alice", kHashA, "admin", "2026-01-01T00:00:00.000Z");
  ASSERT_TRUE(admin.ok()) << admin.error().describe();
  EXPECT_GT(admin.value().id, 0);
  EXPECT_EQ(admin.value().username, "alice");
  EXPECT_EQ(admin.value().role, "admin");
  EXPECT_FALSE(admin.value().last_login_at_utc.has_value());
  EXPECT_EQ(repo.count_users().value(), 1);
  EXPECT_EQ(repo.count_admins().value(), 1);

  // Duplicate usernames and invalid roles are rejected by constraints.
  EXPECT_EQ(repo.create_user("alice", kHashB, "viewer", "t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.create_user("bob", kHashB, "superuser", "t").error().code, ErrorCode::db_error);
  EXPECT_EQ(repo.create_user("", kHashB, "viewer", "t").error().code,
            ErrorCode::invalid_argument);

  const auto bob = repo.create_user("bob", kHashB, "operator", "2026-01-01T00:01:00.000Z");
  ASSERT_TRUE(bob.ok());
  const auto carol = repo.create_user("carol", kHashB, "viewer", "2026-01-01T00:02:00.000Z");
  ASSERT_TRUE(carol.ok());

  const auto fetched = repo.get_user_by_username("bob");
  ASSERT_TRUE(fetched.ok() && fetched.value().has_value());
  EXPECT_EQ(fetched.value()->password_hash, kHashB);
  EXPECT_EQ(fetched.value()->role, "operator");
  const auto by_id = repo.get_user(bob.value().id);
  ASSERT_TRUE(by_id.ok() && by_id.value().has_value());
  EXPECT_EQ(by_id.value()->username, "bob");
  EXPECT_FALSE(repo.get_user(9999).value().has_value());
  EXPECT_FALSE(repo.get_user_by_username("nobody").value().has_value());

  const auto users = repo.list_users();
  ASSERT_TRUE(users.ok());
  ASSERT_EQ(users.value().size(), 3U);
  EXPECT_EQ(users.value()[0].username, "alice");
  EXPECT_EQ(users.value()[1].username, "bob");
  EXPECT_EQ(users.value()[2].username, "carol");

  ASSERT_TRUE(repo.update_user_role(bob.value().id, "admin").ok());
  EXPECT_EQ(repo.count_admins().value(), 2);
  ASSERT_TRUE(repo.update_user_password(bob.value().id, kHashA).ok());
  ASSERT_TRUE(repo.set_last_login(bob.value().id, "2026-01-02T03:04:05.000Z").ok());
  const auto updated = repo.get_user(bob.value().id);
  ASSERT_TRUE(updated.ok() && updated.value().has_value());
  EXPECT_EQ(updated.value()->role, "admin");
  EXPECT_EQ(updated.value()->password_hash, kHashA);
  EXPECT_EQ(updated.value()->last_login_at_utc, "2026-01-02T03:04:05.000Z");

  EXPECT_EQ(repo.update_user_role(9999, "viewer").error().code, ErrorCode::not_found);
  EXPECT_EQ(repo.update_user_password(9999, kHashA).error().code, ErrorCode::not_found);
  EXPECT_EQ(repo.set_last_login(9999, "t").error().code, ErrorCode::not_found);
}

TEST(AuthRepoTest, ManagesSessionsAndDeletesUsersWithTheirSessions) {
  TempDbPath db_path("auth_sessions");
  Database db = open_migrated(db_path);
  AuthRepo repo(db);
  const auto user = repo.create_user("alice", kHashA, "admin", "2026-01-01T00:00:00.000Z");
  ASSERT_TRUE(user.ok());
  const auto other = repo.create_user("bob", kHashA, "viewer", "2026-01-01T00:00:00.000Z");
  ASSERT_TRUE(other.ok());

  ASSERT_TRUE(repo
                  .create_session("hash1", user.value().id, "2026-01-01T00:00:00.000Z",
                                  "2026-01-02T00:00:00.000Z", "2026-01-01T00:00:00.000Z")
                  .ok());
  ASSERT_TRUE(repo
                  .create_session("hash2", user.value().id, "2026-01-01T00:10:00.000Z",
                                  "2026-01-02T00:10:00.000Z", "2026-01-01T00:10:00.000Z")
                  .ok());
  ASSERT_TRUE(repo
                  .create_session("hash3", other.value().id, "2026-01-01T00:20:00.000Z",
                                  "2026-01-02T00:20:00.000Z", "2026-01-01T00:20:00.000Z")
                  .ok());

  const auto session = repo.get_session("hash1");
  ASSERT_TRUE(session.ok() && session.value().has_value());
  EXPECT_EQ(session.value()->user_id, user.value().id);
  EXPECT_EQ(session.value()->username, "alice");
  EXPECT_EQ(session.value()->role, "admin");
  EXPECT_FALSE(session.value()->revoked);
  EXPECT_FALSE(repo.get_session("missing").value().has_value());

  ASSERT_TRUE(repo.touch_session("hash1", "2026-01-01T01:00:00.000Z",
                                 "2026-01-02T01:00:00.000Z")
                  .ok());
  const auto touched = repo.get_session("hash1");
  EXPECT_EQ(touched.value()->last_seen_at_utc, "2026-01-01T01:00:00.000Z");
  EXPECT_EQ(touched.value()->expires_at_utc, "2026-01-02T01:00:00.000Z");

  const auto active =
      repo.list_user_session_hashes(user.value().id, "2026-01-01T00:30:00.000Z");
  ASSERT_TRUE(active.ok());
  ASSERT_EQ(active.value().size(), 2U);
  EXPECT_EQ(active.value()[0], "hash2");  // oldest last_seen first (hash1 was touched)
  EXPECT_EQ(active.value()[1], "hash1");
  EXPECT_TRUE(
      repo.list_user_session_hashes(user.value().id, "2026-01-03T00:00:00.000Z").value().empty());

  const auto revoked = repo.revoke_user_sessions(user.value().id, "hash1");
  ASSERT_TRUE(revoked.ok());
  EXPECT_EQ(revoked.value(), 1);
  EXPECT_TRUE(repo.get_session("hash2").value()->revoked);
  EXPECT_FALSE(repo.get_session("hash1").value()->revoked);
  EXPECT_FALSE(repo.get_session("hash3").value()->revoked);

  ASSERT_TRUE(repo.revoke_session("hash1").ok());
  EXPECT_TRUE(repo.get_session("hash1").value()->revoked);
  EXPECT_EQ(repo.revoke_session("missing").error().code, ErrorCode::not_found);

  // Purge removes revoked and expired sessions.
  const auto purged = repo.purge_expired_sessions("2026-01-01T12:00:00.000Z");
  ASSERT_TRUE(purged.ok());
  EXPECT_EQ(purged.value(), 2);  // hash1 (revoked), hash2 (revoked)
  EXPECT_FALSE(repo.get_session("hash1").value().has_value());
  EXPECT_TRUE(repo.get_session("hash3").value().has_value());
  ASSERT_TRUE(repo.revoke_session("hash3").ok());
  const auto purged_expired = repo.purge_expired_sessions("2026-01-03T00:00:00.000Z");
  ASSERT_TRUE(purged_expired.ok());
  EXPECT_EQ(purged_expired.value(), 1);

  // Deleting a user removes their sessions too.
  ASSERT_TRUE(repo
                  .create_session("hash4", other.value().id, "2026-01-01T00:00:00.000Z",
                                  "2026-02-01T00:00:00.000Z", "2026-01-01T00:00:00.000Z")
                  .ok());
  ASSERT_TRUE(repo.delete_user(other.value().id).ok());
  EXPECT_FALSE(repo.get_user(other.value().id).value().has_value());
  EXPECT_FALSE(repo.get_session("hash4").value().has_value());
  EXPECT_EQ(repo.delete_user(other.value().id).error().code, ErrorCode::not_found);
}

TEST(AuthRepoTest, RecordsAndListsAuditEntriesAndRejectsClosedDb) {
  TempDbPath db_path("auth_audit");
  Database db = open_migrated(db_path);
  AuthRepo repo(db);

  AuditRecord first;
  first.ts_utc = "2026-01-01T00:00:00.000Z";
  first.actor = "alice";
  first.action = "auth.login";
  first.detail_json = R"({"ok":true})";
  first.remote_addr = "192.168.1.10";
  ASSERT_TRUE(repo.insert_audit(first).ok());
  AuditRecord second;
  second.ts_utc = "2026-01-01T00:01:00.000Z";
  second.actor = "system";
  second.action = "config.apply";
  ASSERT_TRUE(repo.insert_audit(second).ok());

  AuditRecord invalid = first;
  invalid.action.clear();
  EXPECT_EQ(repo.insert_audit(invalid).error().code, ErrorCode::invalid_argument);

  const auto entries = repo.list_audit(10);
  ASSERT_TRUE(entries.ok() && entries.value().size() == 2U);
  EXPECT_EQ(entries.value()[0].action, "config.apply");  // newest first
  EXPECT_FALSE(entries.value()[0].remote_addr.has_value());
  EXPECT_EQ(entries.value()[1].action, "auth.login");
  EXPECT_EQ(entries.value()[1].actor, "alice");
  EXPECT_EQ(entries.value()[1].detail_json, R"({"ok":true})");
  EXPECT_EQ(entries.value()[1].remote_addr, "192.168.1.10");
  EXPECT_EQ(repo.list_audit(1).value().size(), 1U);

  Database closed;
  AuthRepo closed_repo(closed);
  EXPECT_EQ(closed_repo.count_admins().error().code, ErrorCode::db_error);
  EXPECT_EQ(closed_repo.list_users().error().code, ErrorCode::db_error);
  EXPECT_EQ(closed_repo.get_session("h").error().code, ErrorCode::db_error);
  EXPECT_EQ(closed_repo.insert_audit(first).error().code, ErrorCode::db_error);
}
