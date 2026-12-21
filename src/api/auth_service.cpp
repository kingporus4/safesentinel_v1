#include "api/auth_service.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/crypto.hpp"
#include "core/time.hpp"

namespace sentinel::api {
namespace {

using core::Error;
using core::ErrorCode;
using core::Status;
using nlohmann::json;

bool constant_time_equals(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty() || a.size() != b.size()) {
    return false;
  }
  return core::crypto::constant_time_equal(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(a.data()), a.size()),
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(b.data()), b.size()));
}

std::string ascii_lower(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool valid_username(std::string_view username) {
  if (username.size() < 3 || username.size() > 64) {
    return false;
  }
  for (const char ch : username) {
    const bool allowed = std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_' ||
                         ch == '-' || ch == '.';
    if (!allowed) {
      return false;
    }
  }
  return true;
}

const std::string& dummy_password_hash() {
  static const std::string hash = [] {
    const auto created =
        core::crypto::hash_password("safe-sentinel-dummy-password-timing-equalization");
    return created ? created.value() : std::string{};
  }();
  return hash;
}

}  // namespace

std::optional<Role> parse_role(std::string_view text) noexcept {
  if (text == "admin") {
    return Role::admin;
  }
  if (text == "operator") {
    return Role::watchman;
  }
  if (text == "viewer") {
    return Role::viewer;
  }
  return std::nullopt;
}

std::string_view to_string(Role role) noexcept {
  switch (role) {
    case Role::admin:
      return "admin";
    case Role::watchman:
      return "operator";
    case Role::viewer:
      return "viewer";
  }
  return "viewer";
}

int role_rank(Role role) noexcept { return static_cast<int>(role); }

AuthService::AuthService(store::AuthRepo& repo, Options options)
    : repo_(&repo), options_(std::move(options)) {
  now_ms_ = options_.now_utc_ms ? options_.now_utc_ms : [] { return core::utc_now_ms(); };
  if (!options_.setup_token_override.empty()) {
    setup_token_ = options_.setup_token_override;
  } else {
    const auto random = core::crypto::random_hex(32);
    setup_token_ = random ? random.value()
                          : std::to_string(now_ms());
  }
  if (!options_.csrf_secret.empty()) {
    csrf_secret_ = options_.csrf_secret;
  } else {
    const auto random = core::crypto::random_hex(32);
    csrf_secret_ = random ? random.value() : std::to_string(now_ms());
  }
  options_.max_failed_logins = std::max(1, options_.max_failed_logins);
  options_.lockout_seconds = std::max(1, options_.lockout_seconds);
  options_.session_idle_seconds = std::max(1, options_.session_idle_seconds);
  options_.session_absolute_seconds =
      std::max(options_.session_idle_seconds, options_.session_absolute_seconds);
  options_.max_sessions_per_user = std::max(1, options_.max_sessions_per_user);
}

std::int64_t AuthService::now_ms() const { return now_ms_(); }

std::string AuthService::csrf_for_hash(std::string_view token_hash) const {
  return core::crypto::hmac_sha256_hex(csrf_secret_, token_hash);
}

void AuthService::audit(std::string_view actor, std::string_view action,
                        std::string_view detail_json, std::string_view remote_addr) const {
  store::AuditRecord record;
  record.ts_utc = core::format_utc_ms(now_ms());
  record.actor = std::string(actor.empty() ? "anonymous" : actor);
  record.action = std::string(action);
  if (!detail_json.empty()) {
    record.detail_json = std::string(detail_json);
  }
  if (!remote_addr.empty()) {
    record.remote_addr = std::string(remote_addr);
  }
  (void)repo_->insert_audit(record);
}

std::string AuthService::failure_key(std::string_view username, std::string_view remote_addr) {
  return ascii_lower(username) + "|" + std::string(remote_addr.empty() ? "-" : remote_addr);
}

std::string AuthService::check_password_policy(std::string_view password,
                                               std::string_view username) {
  if (password.size() < 10) {
    return "password must be at least 10 characters";
  }
  if (password.size() > 256) {
    return "password must be at most 256 characters";
  }
  const std::string lower = ascii_lower(password);
  static constexpr std::string_view kBlockList[] = {
      "password",     "password1",   "password123", "password1234", "1234567890",
      "12345678910",  "qwerty12345", "qwertyuiop",  "letmein123",   "welcome123",
      "admin12345",   "administrator", "changeme123", "safe-sentinel", "safesentinel",
      "iloveyou123",  "abc1234567",  "1111111111",  "0000000000",   "1231231234",
  };
  for (const std::string_view blocked : kBlockList) {
    if (lower == blocked || lower.rfind(std::string(blocked) + "!", 0) == 0) {
      return "password is too common";
    }
  }
  if (!username.empty() && lower == ascii_lower(username)) {
    return "password must not match the username";
  }
  return {};
}

bool AuthService::setup_required() const {
  const auto admins = repo_->count_admins();
  return !admins || admins.value() == 0;
}

Status AuthService::create_initial_admin(std::string_view setup_token, std::string_view username,
                                         std::string_view password,
                                         std::string_view remote_addr) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto admins = repo_->count_admins();
  if (!admins) {
    return Status::error(admins.error().code, admins.error().message, "auth");
  }
  if (admins.value() > 0) {
    return Status::error(ErrorCode::conflict, "setup has already been completed", "auth");
  }
  if (!constant_time_equals(setup_token, setup_token_)) {
    audit("anonymous", "setup.failed", json{{"reason", "invalid_setup_token"}}.dump(),
          remote_addr);
    return Status::error(ErrorCode::unauthorized, "invalid setup token", "auth");
  }
  if (!valid_username(username)) {
    return Status::error(ErrorCode::validation_error,
                         "username must be 3-64 characters of letters, digits, '_', '-' or '.'",
                         "auth");
  }
  const std::string policy = check_password_policy(password, username);
  if (!policy.empty()) {
    return Status::error(ErrorCode::validation_error, policy, "auth");
  }
  const auto hashed = core::crypto::hash_password(password);
  if (!hashed) {
    return Status::error(hashed.error().code, hashed.error().message, "auth");
  }
  const auto created = repo_->create_user(username, hashed.value(), "admin",
                                          core::format_utc_ms(now_ms()));
  if (!created) {
    return Status::error(created.error().code, created.error().message, "auth");
  }
  audit(username, "setup.complete", json{{"user_id", created.value().id}}.dump(), remote_addr);
  return Status::success();
}

core::Result<LoginResult> AuthService::login(std::string_view username, std::string_view password,
                                             std::string_view remote_addr) {
  if (username.empty() || password.empty()) {
    audit("anonymous", "auth.login_failed", json{{"reason", "empty_credentials"}}.dump(),
          remote_addr);
    return Error{ErrorCode::unauthorized, "invalid username or password", "auth"};
  }
  const std::int64_t now = now_ms();
  const std::string key = failure_key(username, remote_addr);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = failures_.find(key);
    if (it != failures_.end() && it->second.locked_until_ms > now) {
      const std::int64_t remaining = (it->second.locked_until_ms - now + 999) / 1000;
      audit(username, "auth.login_failed",
            json{{"reason", "locked_out"}, {"retry_after_seconds", remaining}}.dump(),
            remote_addr);
      return Error{ErrorCode::rate_limited,
                   "too many failed login attempts; try again in " +
                       std::to_string(remaining) + " seconds",
                   "auth"};
    }
    if (it != failures_.end() && it->second.locked_until_ms != 0 &&
        it->second.locked_until_ms <= now) {
      failures_.erase(it);
    }
  }

  const auto fetched = repo_->get_user_by_username(username);
  if (!fetched) {
    return fetched.error();
  }
  bool password_ok = false;
  if (fetched.value().has_value()) {
    const auto verified =
        core::crypto::verify_password(password, fetched.value()->password_hash);
    password_ok = verified && verified.value();
  } else {
    const std::string& dummy = dummy_password_hash();
    if (!dummy.empty()) {
      const auto verified = core::crypto::verify_password(password, dummy);
      static_cast<void>(verified);
    }
    password_ok = false;
  }

  if (!password_ok || !fetched.value().has_value()) {
    int failures_now = 0;
    bool locked = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      FailureState& state = failures_[key];
      ++state.failures;
      failures_now = state.failures;
      if (state.failures >= options_.max_failed_logins) {
        state.locked_until_ms = now + static_cast<std::int64_t>(options_.lockout_seconds) * 1000;
        state.failures = 0;
        locked = true;
      }
    }
    audit(username, "auth.login_failed",
          json{{"reason", locked ? "locked_out" : "invalid_credentials"},
               {"failures", failures_now},
               {"locked", locked}}
              .dump(),
          remote_addr);
    if (locked) {
      return Error{ErrorCode::rate_limited,
                   "too many failed login attempts; account locked for " +
                       std::to_string(options_.lockout_seconds) + " seconds",
                   "auth"};
    }
    return Error{ErrorCode::unauthorized, "invalid username or password", "auth"};
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    failures_.erase(key);
  }

  const store::UserRecord& user = fetched.value().value();
  const std::string now_utc = core::format_utc_ms(now);
  const auto token_result = core::crypto::random_hex(32);
  if (!token_result) {
    return token_result.error();
  }
  const std::string& token = token_result.value();
  const std::string token_hash = core::crypto::sha256_hex(token);
  const std::string expires_utc =
      core::format_utc_ms(now + static_cast<std::int64_t>(options_.session_absolute_seconds) * 1000);

  // Cap concurrent sessions per user; revoke oldest sessions first.
  const auto existing = repo_->list_user_session_hashes(user.id, now_utc);
  if (existing) {
    const std::size_t max_sessions = static_cast<std::size_t>(options_.max_sessions_per_user);
    if (existing.value().size() >= max_sessions) {
      const std::size_t to_revoke = existing.value().size() - max_sessions + 1;
      for (std::size_t i = 0; i < to_revoke && i < existing.value().size(); ++i) {
        (void)repo_->revoke_session(existing.value()[i]);
      }
    }
  }
  const Status created =
      repo_->create_session(token_hash, user.id, now_utc, expires_utc, now_utc);
  if (!created) {
    return created.error();
  }
  (void)repo_->set_last_login(user.id, now_utc);
  audit(user.username, "auth.login", json{{"role", user.role}}.dump(), remote_addr);

  LoginResult result;
  result.user.id = user.id;
  result.user.username = user.username;
  result.user.role = parse_role(user.role).value_or(Role::viewer);
  result.session_token = token;
  result.csrf_token = csrf_for_hash(token_hash);
  return result;
}

core::Result<AuthContext> AuthService::authenticate(std::string_view session_token) {
  if (session_token.empty()) {
    return Error{ErrorCode::unauthorized, "authentication required", "auth"};
  }
  const std::string token_hash = core::crypto::sha256_hex(session_token);
  const auto fetched = repo_->get_session(token_hash);
  if (!fetched) {
    return fetched.error();
  }
  if (!fetched.value().has_value()) {
    return Error{ErrorCode::unauthorized, "invalid session", "auth"};
  }
  const store::SessionRecord& record = fetched.value().value();
  if (record.revoked) {
    return Error{ErrorCode::unauthorized, "session has been revoked", "auth"};
  }
  const std::int64_t now = now_ms();
  const auto expires_ms = core::parse_utc_ms(record.expires_at_utc);
  const auto last_seen_ms = core::parse_utc_ms(record.last_seen_at_utc);
  bool expired = false;
  if (!expires_ms || now >= expires_ms.value()) {
    expired = true;
  }
  if (!last_seen_ms ||
      now - last_seen_ms.value() >=
          static_cast<std::int64_t>(options_.session_idle_seconds) * 1000) {
    expired = true;
  }
  if (expired) {
    (void)repo_->revoke_session(token_hash);
    return Error{ErrorCode::unauthorized, "session expired; please sign in again", "auth"};
  }
  const Status touched =
      repo_->touch_session(token_hash, core::format_utc_ms(now), record.expires_at_utc);
  if (!touched) {
    return Error{touched.error().code, touched.error().message, "auth"};
  }
  AuthContext context;
  context.user.id = record.user_id;
  context.user.username = record.username;
  context.user.role = parse_role(record.role).value_or(Role::viewer);
  context.token_hash = token_hash;
  context.csrf_token = csrf_for_hash(token_hash);
  return context;
}

Status AuthService::logout(std::string_view session_token, std::string_view actor) {
  if (session_token.empty()) {
    return Status::error(ErrorCode::unauthorized, "not authenticated", "auth");
  }
  const std::string token_hash = core::crypto::sha256_hex(session_token);
  const Status revoked = repo_->revoke_session(token_hash);
  if (!revoked && revoked.error().code != ErrorCode::not_found) {
    return revoked;
  }
  audit(actor, "auth.logout", {}, "");
  return Status::success();
}

Status AuthService::change_password(const AuthContext& context, std::string_view current_password,
                                    std::string_view new_password) {
  const auto fetched = repo_->get_user(context.user.id);
  if (!fetched) {
    return Status::error(fetched.error().code, fetched.error().message, "auth");
  }
  if (!fetched.value().has_value()) {
    return Status::error(ErrorCode::unauthorized, "user no longer exists", "auth");
  }
  const auto verified =
      core::crypto::verify_password(current_password, fetched.value()->password_hash);
  if (!verified || !verified.value()) {
    return Status::error(ErrorCode::unauthorized, "current password is incorrect", "auth");
  }
  const std::string policy = check_password_policy(new_password, fetched.value()->username);
  if (!policy.empty()) {
    return Status::error(ErrorCode::validation_error, policy, "auth");
  }
  const auto hashed = core::crypto::hash_password(new_password);
  if (!hashed) {
    return Status::error(hashed.error().code, hashed.error().message, "auth");
  }
  const Status updated = repo_->update_user_password(context.user.id, hashed.value());
  if (!updated) {
    return Status::error(updated.error().code, updated.error().message, "auth");
  }
  (void)repo_->revoke_user_sessions(context.user.id, context.token_hash);
  audit(context.user.username, "auth.password_change", {}, "");
  return Status::success();
}

bool AuthService::validate_csrf(const AuthContext& context, std::string_view candidate) const noexcept {
  return constant_time_equals(context.csrf_token, candidate);
}

void AuthService::record_audit(std::string_view actor, std::string_view action,
                               std::string_view detail_json, std::string_view remote_addr) {
  audit(actor, action, detail_json, remote_addr);
}

core::Result<std::vector<store::UserRecord>> AuthService::list_users() const {
  return repo_->list_users();
}

core::Result<AuthUser> AuthService::create_user(std::string_view username,
                                                std::string_view password, Role role,
                                                std::string_view actor,
                                                std::string_view remote_addr) {
  if (!valid_username(username)) {
    return Error{ErrorCode::validation_error,
                 "username must be 3-64 characters of letters, digits, '_', '-' or '.'", "auth"};
  }
  const std::string policy = check_password_policy(password, username);
  if (!policy.empty()) {
    return Error{ErrorCode::validation_error, policy, "auth"};
  }
  const auto existing = repo_->get_user_by_username(username);
  if (!existing) {
    return existing.error();
  }
  if (existing.value().has_value()) {
    return Error{ErrorCode::conflict, "username '" + std::string(username) + "' already exists",
                 "auth"};
  }
  const auto hashed = core::crypto::hash_password(password);
  if (!hashed) {
    return hashed.error();
  }
  const auto created = repo_->create_user(username, hashed.value(), to_string(role),
                                          core::format_utc_ms(now_ms()));
  if (!created) {
    return created.error();
  }
  audit(actor, "user.create",
        json{{"user_id", created.value().id}, {"username", std::string(username)},
             {"role", std::string(to_string(role))}}
            .dump(),
        remote_addr);
  return AuthUser{created.value().id, created.value().username, role};
}

Status AuthService::update_user(std::int64_t user_id, const std::optional<Role>& role,
                                const std::optional<std::string>& new_password,
                                const AuthContext& actor, std::string_view remote_addr) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto fetched = repo_->get_user(user_id);
  if (!fetched) {
    return Status::error(fetched.error().code, fetched.error().message, "auth");
  }
  if (!fetched.value().has_value()) {
    return Status::error(ErrorCode::not_found, "user not found", "auth");
  }
  const store::UserRecord& target = fetched.value().value();
  json detail{{"user_id", user_id}};
  if (role.has_value()) {
    if (target.role == "admin" && *role != Role::admin) {
      const auto admins = repo_->count_admins();
      if (!admins) {
        return Status::error(admins.error().code, admins.error().message, "auth");
      }
      if (admins.value() <= 1) {
        return Status::error(ErrorCode::conflict, "cannot demote the last admin user", "auth");
      }
    }
    const Status updated = repo_->update_user_role(user_id, to_string(*role));
    if (!updated) {
      return Status::error(updated.error().code, updated.error().message, "auth");
    }
    detail["role"] = std::string(to_string(*role));
  }
  if (new_password.has_value()) {
    const std::string policy = check_password_policy(*new_password, target.username);
    if (!policy.empty()) {
      return Status::error(ErrorCode::validation_error, policy, "auth");
    }
    const auto hashed = core::crypto::hash_password(*new_password);
    if (!hashed) {
      return Status::error(hashed.error().code, hashed.error().message, "auth");
    }
    const Status updated = repo_->update_user_password(user_id, hashed.value());
    if (!updated) {
      return Status::error(updated.error().code, updated.error().message, "auth");
    }
    const std::string keep = user_id == actor.user.id ? actor.token_hash : std::string{};
    (void)repo_->revoke_user_sessions(user_id, keep);
    detail["password_changed"] = true;
  }
  audit(actor.user.username, "user.update", detail.dump(), remote_addr);
  return Status::success();
}

Status AuthService::delete_user(std::int64_t user_id, const AuthContext& actor,
                                std::string_view remote_addr) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto fetched = repo_->get_user(user_id);
  if (!fetched) {
    return Status::error(fetched.error().code, fetched.error().message, "auth");
  }
  if (!fetched.value().has_value()) {
    return Status::error(ErrorCode::not_found, "user not found", "auth");
  }
  const store::UserRecord& target = fetched.value().value();
  if (target.role == "admin") {
    const auto admins = repo_->count_admins();
    if (!admins) {
      return Status::error(admins.error().code, admins.error().message, "auth");
    }
    if (admins.value() <= 1) {
      return Status::error(ErrorCode::conflict, "cannot delete the last admin user", "auth");
    }
  }
  if (target.id == actor.user.id) {
    return Status::error(ErrorCode::conflict, "cannot delete the currently signed-in account",
                         "auth");
  }
  const Status deleted = repo_->delete_user(user_id);
  if (!deleted) {
    return Status::error(deleted.error().code, deleted.error().message, "auth");
  }
  audit(actor.user.username, "user.delete",
        json{{"user_id", user_id}, {"username", target.username}}.dump(), remote_addr);
  return Status::success();
}

}  // namespace sentinel::api
