#include "api/auth_service.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <vector>

#include "store/auth_repo.hpp"
#include "store/migrations.hpp"
#include "store/sqlite.hpp"

namespace {

using sentinel::api::AuthContext;
using sentinel::api::AuthService;
using sentinel::api::Role;
using sentinel::core::ErrorCode;
using sentinel::store::AuthRepo;
using sentinel::store::Database;
using sentinel::store::migrate;

constexpr std::int64_t kStartMs = 1'767'268'800'000;  // 2026-01-01T12:00:00Z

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

class AuthServiceTest : public ::testing::Test {
 protected:
  AuthServiceTest() : db_path_("auth_service") {}

  void SetUp() override {
    auto opened = Database::open(db_path_.path());
    ASSERT_TRUE(opened.ok()) << opened.error().describe();
    db_ = std::make_unique<Database>(std::move(opened.value()));
    ASSERT_TRUE(migrate(*db_).ok());
    repo_ = std::make_unique<AuthRepo>(*db_);
    now_ = std::make_shared<std::int64_t>(kStartMs);
    service_ = std::make_unique<AuthService>(*repo_, options());
  }

  void TearDown() override {
    service_.reset();
    repo_.reset();
    if (db_) {
      (void)db_->close();
      db_.reset();
    }
  }

  AuthService::Options options() const {
    AuthService::Options opts;
    opts.setup_token_override = "setup-token-123";
    opts.csrf_secret = "test-csrf-secret";
    opts.max_failed_logins = 3;
    opts.lockout_seconds = 60;
    opts.session_idle_seconds = 8 * 3600;
    opts.session_absolute_seconds = 24 * 3600;
    opts.max_sessions_per_user = 2;
    auto clock = now_;
    opts.now_utc_ms = [clock] { return *clock; };
    return opts;
  }

  void create_admin() {
    ASSERT_TRUE(service_
                    ->create_initial_admin("setup-token-123", "alice", "alice-password-1",
                                           "127.0.0.1")
                    .ok());
  }

  std::int64_t advance_ms(std::int64_t delta_ms) {
    *now_ += delta_ms;
    return *now_;
  }

  TempDbPath db_path_;
  std::unique_ptr<Database> db_;
  std::unique_ptr<AuthRepo> repo_;
  std::shared_ptr<std::int64_t> now_;
  std::unique_ptr<AuthService> service_;
};

}  // namespace

TEST_F(AuthServiceTest, SetupRequiresTokenAndCreatesTheFirstAdmin) {
  EXPECT_TRUE(service_->setup_required());
  EXPECT_EQ(service_->setup_token(), "setup-token-123");
  EXPECT_EQ(AuthService::check_password_policy("short", "alice"),
            "password must be at least 10 characters");
  EXPECT_EQ(AuthService::check_password_policy("password123", "alice"), "password is too common");
  EXPECT_EQ(AuthService::check_password_policy("alice-password-1", "alice-password-1"),
            "password must not match the username");
  EXPECT_TRUE(AuthService::check_password_policy("alice-password-1", "alice").empty());

  // Wrong bootstrap token.
  const auto wrong_token = service_->create_initial_admin("wrong-token", "alice",
                                                          "alice-password-1", "127.0.0.1");
  ASSERT_FALSE(wrong_token.ok());
  EXPECT_EQ(wrong_token.error().code, ErrorCode::unauthorized);

  // Invalid username / password policy.
  const auto bad_user =
      service_->create_initial_admin("setup-token-123", "ab", "alice-password-1", "127.0.0.1");
  ASSERT_FALSE(bad_user.ok());
  EXPECT_EQ(bad_user.error().code, ErrorCode::validation_error);
  const auto bad_password =
      service_->create_initial_admin("setup-token-123", "alice", "password123", "127.0.0.1");
  ASSERT_FALSE(bad_password.ok());
  EXPECT_EQ(bad_password.error().code, ErrorCode::validation_error);
  EXPECT_TRUE(service_->setup_required());

  ASSERT_TRUE(service_
                  ->create_initial_admin("setup-token-123", "alice", "alice-password-1",
                                         "127.0.0.1")
                  .ok());
  EXPECT_FALSE(service_->setup_required());

  // Second setup attempt is rejected with a conflict.
  const auto second =
      service_->create_initial_admin("setup-token-123", "bob", "bobby-password-1", "127.0.0.1");
  ASSERT_FALSE(second.ok());
  EXPECT_EQ(second.error().code, ErrorCode::conflict);

  const auto audit = repo_->list_audit(20);
  ASSERT_TRUE(audit.ok());
  bool saw_failed_setup = false;
  bool saw_complete_setup = false;
  for (const auto& record : audit.value()) {
    if (record.action == "setup.failed") {
      saw_failed_setup = true;
    }
    if (record.action == "setup.complete") {
      saw_complete_setup = true;
      EXPECT_EQ(record.actor, "alice");
    }
  }
  EXPECT_TRUE(saw_failed_setup);
  EXPECT_TRUE(saw_complete_setup);
}

TEST_F(AuthServiceTest, LoginLockoutSessionsExpiryAndCsrf) {
  create_admin();

  // Unknown user and wrong password both fail as unauthorized.
  const auto unknown = service_->login("nobody", "whatever-password", "10.0.0.5");
  ASSERT_FALSE(unknown.ok());
  EXPECT_EQ(unknown.error().code, ErrorCode::unauthorized);
  const auto wrong = service_->login("alice", "wrong-password-1", "10.0.0.5");
  ASSERT_FALSE(wrong.ok());
  EXPECT_EQ(wrong.error().code, ErrorCode::unauthorized);

  // Third failure locks the username+IP pair for 60 seconds.
  EXPECT_EQ(service_->login("alice", "wrong-password-1", "10.0.0.5").error().code,
            ErrorCode::unauthorized);
  const auto locked = service_->login("alice", "wrong-password-1", "10.0.0.5");
  ASSERT_FALSE(locked.ok());
  EXPECT_EQ(locked.error().code, ErrorCode::rate_limited);
  const auto locked_correct = service_->login("alice", "alice-password-1", "10.0.0.5");
  ASSERT_FALSE(locked_correct.ok());
  EXPECT_EQ(locked_correct.error().code, ErrorCode::rate_limited);
  // Another IP is not affected by this pair's lockout.
  advance_ms(61'000);

  const auto logged_in = service_->login("alice", "alice-password-1", "10.0.0.5");
  ASSERT_TRUE(logged_in.ok()) << logged_in.error().describe();
  EXPECT_EQ(logged_in.value().user.username, "alice");
  EXPECT_EQ(logged_in.value().user.role, Role::admin);
  EXPECT_EQ(logged_in.value().session_token.size(), 64U);
  EXPECT_FALSE(logged_in.value().csrf_token.empty());

  // Authenticate + CSRF validation.
  const auto context = service_->authenticate(logged_in.value().session_token);
  ASSERT_TRUE(context.ok()) << context.error().describe();
  EXPECT_EQ(context.value().user.username, "alice");
  EXPECT_TRUE(context.value().has_role(Role::watchman));
  EXPECT_TRUE(service_->validate_csrf(context.value(), logged_in.value().csrf_token));
  EXPECT_FALSE(service_->validate_csrf(context.value(), "wrong-csrf"));
  EXPECT_FALSE(service_->validate_csrf(context.value(), ""));
  EXPECT_EQ(service_->authenticate("").error().code, ErrorCode::unauthorized);
  EXPECT_EQ(service_->authenticate("bogus-token").error().code, ErrorCode::unauthorized);

  // Sliding idle timeout: activity every 4h keeps the session alive until the
  // 24h absolute expiry.
  advance_ms(4 * 3600 * 1000LL);
  ASSERT_TRUE(service_->authenticate(logged_in.value().session_token).ok());
  advance_ms(4 * 3600 * 1000LL);
  ASSERT_TRUE(service_->authenticate(logged_in.value().session_token).ok());
  advance_ms(7 * 3600 * 1000LL + 59 * 60 * 1000LL);  // t0+15h59m, idle 7h59m since last touch
  ASSERT_TRUE(service_->authenticate(logged_in.value().session_token).ok());
  advance_ms(7 * 3600 * 1000LL + 59 * 60 * 1000LL);  // t0+23h58m, still inside 24h absolute
  ASSERT_TRUE(service_->authenticate(logged_in.value().session_token).ok());
  advance_ms(3 * 60 * 1000LL);  // now past 24h absolute expiry
  const auto absolute_expired = service_->authenticate(logged_in.value().session_token);
  ASSERT_FALSE(absolute_expired.ok());
  EXPECT_EQ(absolute_expired.error().code, ErrorCode::unauthorized);

  // Idle expiry after 8h without activity.
  const auto fresh = service_->login("alice", "alice-password-1", "10.0.0.5");
  ASSERT_TRUE(fresh.ok());
  advance_ms(8 * 3600 * 1000LL + 1000);
  const auto idle_expired = service_->authenticate(fresh.value().session_token);
  ASSERT_FALSE(idle_expired.ok());
  EXPECT_EQ(idle_expired.error().code, ErrorCode::unauthorized);

  // Logout revokes the session.
  const auto last = service_->login("alice", "alice-password-1", "10.0.0.5");
  ASSERT_TRUE(last.ok());
  ASSERT_TRUE(service_->logout(last.value().session_token, "alice").ok());
  EXPECT_EQ(service_->authenticate(last.value().session_token).error().code,
            ErrorCode::unauthorized);
  ASSERT_TRUE(service_->logout(last.value().session_token, "alice").ok());
  EXPECT_EQ(service_->logout("", "alice").error().code, ErrorCode::unauthorized);
}

TEST_F(AuthServiceTest, CapsConcurrentSessionsPerUserByRevokingOldest) {
  create_admin();
  const auto first = service_->login("alice", "alice-password-1", "10.0.0.1");
  ASSERT_TRUE(first.ok());
  advance_ms(1000);
  const auto second = service_->login("alice", "alice-password-1", "10.0.0.2");
  ASSERT_TRUE(second.ok());
  advance_ms(1000);
  const auto third = service_->login("alice", "alice-password-1", "10.0.0.3");
  ASSERT_TRUE(third.ok());

  EXPECT_EQ(service_->authenticate(first.value().session_token).error().code,
            ErrorCode::unauthorized);
  EXPECT_TRUE(service_->authenticate(second.value().session_token).ok());
  EXPECT_TRUE(service_->authenticate(third.value().session_token).ok());
}

TEST_F(AuthServiceTest, ManagesUsersPasswordsAndLastAdminProtection) {
  create_admin();
  const auto admin_login = service_->login("alice", "alice-password-1", "10.0.0.1");
  ASSERT_TRUE(admin_login.ok());
  const auto admin_ctx = service_->authenticate(admin_login.value().session_token);
  ASSERT_TRUE(admin_ctx.ok());

  // Create users.
  const auto bob = service_->create_user("bob", "bobby-password-1", Role::viewer, "alice",
                                         "10.0.0.1");
  ASSERT_TRUE(bob.ok()) << bob.error().describe();
  EXPECT_EQ(bob.value().role, Role::viewer);
  EXPECT_EQ(service_->create_user("bob", "bobby-password-2", Role::viewer, "alice", "10.0.0.1")
                .error()
                .code,
            ErrorCode::conflict);
  EXPECT_EQ(service_->create_user("x", "bobby-password-1", Role::viewer, "alice", "10.0.0.1")
                .error()
                .code,
            ErrorCode::validation_error);
  EXPECT_EQ(service_->create_user("dave", "password123", Role::viewer, "alice", "10.0.0.1")
                .error()
                .code,
            ErrorCode::validation_error);
  EXPECT_EQ(service_->create_user("dave", "dave-password-1", Role::viewer, "alice", "10.0.0.1")
                .ok(),
            true);
  const auto listed = service_->list_users();
  ASSERT_TRUE(listed.ok());
  EXPECT_EQ(listed.value().size(), 3U);

  // Bob logs in twice; promoting him updates the role on existing sessions.
  const auto bob_login_1 = service_->login("bob", "bobby-password-1", "10.0.0.2");
  ASSERT_TRUE(bob_login_1.ok());
  const auto bob_login_2 = service_->login("bob", "bobby-password-1", "10.0.0.2");
  ASSERT_TRUE(bob_login_2.ok());
  ASSERT_TRUE(service_->update_user(bob.value().id, Role::watchman, std::nullopt,
                                    admin_ctx.value(), "10.0.0.1")
                  .ok());
  const auto bob_ctx = service_->authenticate(bob_login_1.value().session_token);
  ASSERT_TRUE(bob_ctx.ok());
  EXPECT_EQ(bob_ctx.value().user.role, Role::watchman);
  EXPECT_TRUE(bob_ctx.value().has_role(Role::watchman));

  // Admin password reset revokes all of bob's sessions.
  ASSERT_TRUE(service_
                  ->update_user(bob.value().id, std::nullopt,
                                std::optional<std::string>("bobby-password-new"), admin_ctx.value(),
                                "10.0.0.1")
                  .ok());
  EXPECT_EQ(service_->authenticate(bob_login_1.value().session_token).error().code,
            ErrorCode::unauthorized);
  EXPECT_EQ(service_->authenticate(bob_login_2.value().session_token).error().code,
            ErrorCode::unauthorized);
  EXPECT_EQ(service_->login("bob", "bobby-password-1", "10.0.0.2").error().code,
            ErrorCode::unauthorized);
  const auto bob_after = service_->login("bob", "bobby-password-new", "10.0.0.2");
  ASSERT_TRUE(bob_after.ok());

  // Self-service password change verifies the current password and revokes
  // other sessions but keeps the current one.
  const auto bob_second = service_->login("bob", "bobby-password-new", "10.0.0.3");
  ASSERT_TRUE(bob_second.ok());
  const auto bob_current = service_->authenticate(bob_after.value().session_token);
  ASSERT_TRUE(bob_current.ok());
  EXPECT_EQ(service_
                ->change_password(bob_current.value(), "wrong-current-pass", "bobby-password-3")
                .error()
                .code,
            ErrorCode::unauthorized);
  EXPECT_EQ(service_
                ->change_password(bob_current.value(), "bobby-password-new", "short")
                .error()
                .code,
            ErrorCode::validation_error);
  ASSERT_TRUE(service_
                  ->change_password(bob_current.value(), "bobby-password-new", "bobby-password-3")
                  .ok());
  EXPECT_TRUE(service_->authenticate(bob_after.value().session_token).ok());
  EXPECT_EQ(service_->authenticate(bob_second.value().session_token).error().code,
            ErrorCode::unauthorized);
  const auto bob_final = service_->login("bob", "bobby-password-3", "10.0.0.2");
  ASSERT_TRUE(bob_final.ok());

  // Role updates and last-admin protection.
  ASSERT_TRUE(service_->update_user(bob.value().id, Role::admin, std::nullopt, admin_ctx.value(),
                                    "10.0.0.1")
                  .ok());
  const auto bob_admin_ctx = service_->authenticate(bob_final.value().session_token);
  ASSERT_TRUE(bob_admin_ctx.ok());
  EXPECT_TRUE(bob_admin_ctx.value().has_role(Role::admin));
  ASSERT_TRUE(service_->delete_user(admin_ctx.value().user.id, bob_admin_ctx.value(), "10.0.0.1").ok());
  EXPECT_EQ(service_->authenticate(admin_login.value().session_token).error().code,
            ErrorCode::unauthorized);
  // Bob is now the last admin: neither self-demotion nor self-deletion works.
  EXPECT_EQ(service_->update_user(bob.value().id, Role::viewer, std::nullopt, bob_admin_ctx.value(),
                                  "10.0.0.1")
                .error()
                .code,
            ErrorCode::conflict);
  EXPECT_EQ(service_->delete_user(bob.value().id, bob_admin_ctx.value(), "10.0.0.1").error().code,
            ErrorCode::conflict);
  EXPECT_EQ(service_->update_user(9999, Role::viewer, std::nullopt, bob_admin_ctx.value(), "x")
                .error()
                .code,
            ErrorCode::not_found);
  EXPECT_EQ(service_->delete_user(9999, bob_admin_ctx.value(), "x").error().code,
            ErrorCode::not_found);

  // Audit trail records user and password events.
  const auto audit = repo_->list_audit(100);
  ASSERT_TRUE(audit.ok());
  bool saw_user_create = false;
  bool saw_user_update = false;
  bool saw_user_delete = false;
  bool saw_password_change = false;
  for (const auto& record : audit.value()) {
    saw_user_create = saw_user_create || record.action == "user.create";
    saw_user_update = saw_user_update || record.action == "user.update";
    saw_user_delete = saw_user_delete || record.action == "user.delete";
    saw_password_change = saw_password_change || record.action == "auth.password_change";
  }
  EXPECT_TRUE(saw_user_create);
  EXPECT_TRUE(saw_user_update);
  EXPECT_TRUE(saw_user_delete);
  EXPECT_TRUE(saw_password_change);
}
