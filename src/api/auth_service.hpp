#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/auth_repo.hpp"

namespace sentinel::api {

// Roles in ascending privilege order (Section 11.2 RBAC matrix). The
// "watchman" enumerator is the operator role (operator is a C++ keyword); its
// canonical string name is "operator".
enum class Role { viewer = 0, watchman = 1, admin = 2 };

std::optional<Role> parse_role(std::string_view text) noexcept;
std::string_view to_string(Role role) noexcept;
int role_rank(Role role) noexcept;

struct AuthUser {
  std::int64_t id = 0;
  std::string username;
  Role role = Role::viewer;
};

// Authenticated request context produced from the session cookie.
struct AuthContext {
  AuthUser user;
  std::string token_hash;  // SHA-256 hex of the raw session token
  std::string csrf_token;  // HMAC(csrf_secret, token_hash)

  [[nodiscard]] bool has_role(Role minimum) const noexcept {
    return role_rank(user.role) >= role_rank(minimum);
  }
};

struct LoginResult {
  AuthUser user;
  std::string session_token;  // raw 256-bit token for the HttpOnly cookie
  std::string csrf_token;
};

// Authentication, session, CSRF, lockout and user management service
// (Sections 6.15 / 11.2). Backed by AuthRepo; all methods are thread-safe.
class AuthService {
 public:
  struct Options {
    // Fixed bootstrap token (tests/automation); empty = generate 256-bit token.
    std::string setup_token_override;
    // Persistent HMAC secret for CSRF tokens (hex); empty = random per process.
    std::string csrf_secret;
    int max_failed_logins = 5;
    int lockout_seconds = 300;
    int session_idle_seconds = 8 * 3600;
    int session_absolute_seconds = 24 * 3600;
    int max_sessions_per_user = 10;
    std::function<std::int64_t()> now_utc_ms;  // tests can inject a clock
  };

  AuthService(store::AuthRepo& repo, Options options);

  // True while no admin account exists (first-run setup wizard needed).
  [[nodiscard]] bool setup_required() const;
  [[nodiscard]] const std::string& setup_token() const noexcept { return setup_token_; }

  // First-run bootstrap: creates the first admin when none exists and the
  // bootstrap token matches.
  core::Status create_initial_admin(std::string_view setup_token, std::string_view username,
                                    std::string_view password, std::string_view remote_addr);

  // Verifies credentials, applies lockout policy and opens a session.
  // Errors: unauthorized (bad credentials), rate_limited (locked out).
  core::Result<LoginResult> login(std::string_view username, std::string_view password,
                                  std::string_view remote_addr);

  // Validates a raw session cookie token (absolute + idle expiry) and slides
  // the idle timestamp.
  core::Result<AuthContext> authenticate(std::string_view session_token);

  core::Status logout(std::string_view session_token, std::string_view actor);
  core::Status change_password(const AuthContext& context, std::string_view current_password,
                               std::string_view new_password);

  // CSRF: expected header value for a session context; constant-time compare.
  [[nodiscard]] bool validate_csrf(const AuthContext& context,
                                   std::string_view candidate) const noexcept;

  // --- Admin user management ----------------------------------------------
  core::Result<std::vector<store::UserRecord>> list_users() const;
  core::Result<AuthUser> create_user(std::string_view username, std::string_view password,
                                     Role role, std::string_view actor,
                                     std::string_view remote_addr);
  core::Status update_user(std::int64_t user_id, const std::optional<Role>& role,
                           const std::optional<std::string>& new_password,
                           const AuthContext& actor, std::string_view remote_addr);
  core::Status delete_user(std::int64_t user_id, const AuthContext& actor,
                           std::string_view remote_addr);

  // Password policy (>= 10 chars, common-password block list, not the
  // username). Returns an empty string when acceptable, else a reason.
  static std::string check_password_policy(std::string_view password,
                                           std::string_view username = {});

  // Records an audit_log entry (routes record config/user/evidence actions).
  void record_audit(std::string_view actor, std::string_view action,
                    std::string_view detail_json, std::string_view remote_addr);

 private:
  struct FailureState {
    int failures = 0;
    std::int64_t locked_until_ms = 0;
  };

  std::int64_t now_ms() const;
  std::string csrf_for_hash(std::string_view token_hash) const;
  void audit(std::string_view actor, std::string_view action, std::string_view detail_json,
             std::string_view remote_addr) const;
  static std::string failure_key(std::string_view username, std::string_view remote_addr);

  store::AuthRepo* repo_;
  Options options_;
  std::string setup_token_;
  std::string csrf_secret_;
  std::string dummy_hash_;
  std::function<std::int64_t()> now_ms_;
  mutable std::mutex mutex_;
  std::map<std::string, FailureState> failures_;
};

}  // namespace sentinel::api
