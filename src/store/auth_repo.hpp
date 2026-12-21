#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// Row of the users table (Section 7.4). password_hash is an Argon2id PHC
// string produced by core::crypto::hash_password().
struct UserRecord {
  std::int64_t id = 0;
  std::string username;
  std::string password_hash;
  std::string role;  // admin | operator | viewer
  std::string created_at_utc;
  std::optional<std::string> last_login_at_utc;
};

// Row of the sessions table joined with the owning user's username/role.
struct SessionRecord {
  std::string token_hash;  // SHA-256 hex of the session token
  std::int64_t user_id = 0;
  std::string created_at_utc;
  std::string expires_at_utc;   // absolute expiry (24 h)
  std::string last_seen_at_utc;  // idle timeout reference (8 h)
  bool revoked = false;
  std::string username;
  std::string role;
};

// Row of the audit_log table.
struct AuditRecord {
  std::int64_t id = 0;
  std::string ts_utc;
  std::string actor;
  std::string action;  // e.g. auth.login, config.apply, event.ack, clip.download
  std::optional<std::string> detail_json;
  std::optional<std::string> remote_addr;
};

// AuthRepo: users, sessions and audit log persistence (Sections 7.4 / 11.2).
class AuthRepo {
 public:
  explicit AuthRepo(Database& db) : db_(&db) {}

  // --- Users ---------------------------------------------------------------
  Result<int> count_users() const;
  Result<int> count_admins() const;
  Result<UserRecord> create_user(std::string_view username, std::string_view password_hash,
                                 std::string_view role, std::string_view created_at_utc) const;
  Result<std::optional<UserRecord>> get_user(std::int64_t id) const;
  Result<std::optional<UserRecord>> get_user_by_username(std::string_view username) const;
  Result<std::vector<UserRecord>> list_users() const;
  Status update_user_role(std::int64_t id, std::string_view role) const;
  Status update_user_password(std::int64_t id, std::string_view password_hash) const;
  Status set_last_login(std::int64_t id, std::string_view ts_utc) const;
  // Deletes the user and their sessions. Returns not_found when missing.
  Status delete_user(std::int64_t id) const;

  // --- Sessions ------------------------------------------------------------
  Status create_session(std::string_view token_hash, std::int64_t user_id,
                        std::string_view created_at_utc, std::string_view expires_at_utc,
                        std::string_view last_seen_at_utc) const;
  Result<std::optional<SessionRecord>> get_session(std::string_view token_hash) const;
  Status touch_session(std::string_view token_hash, std::string_view last_seen_at_utc,
                       std::string_view expires_at_utc) const;
  Status revoke_session(std::string_view token_hash) const;
  // Revokes all sessions of a user except `except_token_hash` (may be empty).
  // Returns the number of revoked sessions.
  Result<int> revoke_user_sessions(std::int64_t user_id, std::string_view except_token_hash) const;
  // Active (not revoked, not expired) session hashes for a user, oldest first.
  Result<std::vector<std::string>> list_user_session_hashes(std::int64_t user_id,
                                                            std::string_view now_utc) const;
  // Deletes sessions whose absolute expiry is older than `now_utc`.
  Result<int> purge_expired_sessions(std::string_view now_utc) const;

  // --- Audit log -----------------------------------------------------------
  Status insert_audit(const AuditRecord& record) const;
  Result<std::vector<AuditRecord>> list_audit(std::size_t limit = 100) const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
