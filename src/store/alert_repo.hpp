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

// Row of the alerts table (SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4): one
// delivery attempt queue item per (event, channel, purpose).
struct AlertRecord {
  std::int64_t id = 0;
  std::string event_id;
  std::string channel_id;
  std::string purpose = "alert";  // alert | clip_ready | event_closed
  std::string idempotency_key;
  std::optional<std::string> destination;
  std::optional<std::string> payload_summary;
  std::string status = "pending";
  // pending | sent | failed_retryable | failed_permanent | suppressed | cancelled
  int attempts = 0;
  int max_attempts = 8;
  std::optional<std::string> next_attempt_at_utc;
  std::optional<std::string> last_error;
  std::optional<int> http_status;
  std::string created_at_utc;
  std::optional<std::string> sent_at_utc;
  std::string updated_at_utc;
};

struct AlertEnqueueResult {
  std::int64_t id = 0;
  bool inserted = false;  // false: idempotency_key already existed
};

// AlertRepo: durable outbox for alert delivery (Section 6.12).
class AlertRepo {
 public:
  explicit AlertRepo(Database& db) : db_(&db) {}

  // Inserts a row unless the idempotency key already exists; returns the new
  // or existing row id.
  Result<AlertEnqueueResult> enqueue(const AlertRecord& record) const;

  // Rows due for a delivery attempt at `now_utc` ordered oldest first.
  Result<std::vector<AlertRecord>> list_due(std::string_view now_utc,
                                            std::size_t limit = 16) const;
  Result<std::optional<AlertRecord>> get(std::int64_t id) const;

  // Records one delivery attempt (attempts/status/next attempt/error/code).
  Status record_attempt(std::int64_t id, std::string_view status, int attempts,
                        const std::optional<std::string>& next_attempt_at_utc,
                        const std::optional<std::string>& last_error,
                        std::optional<int> http_status, std::string_view updated_at_utc,
                        const std::optional<std::string>& sent_at_utc) const;

  // Marks a row suppressed/cancelled/failed without a delivery attempt.
  Status set_status(std::int64_t id, std::string_view status, std::string_view updated_at_utc,
                    const std::optional<std::string>& last_error = std::nullopt) const;

  Result<std::vector<AlertRecord>> list_by_event(std::string_view event_id) const;
  Result<std::vector<AlertRecord>> list_recent(std::size_t limit = 100) const;
  // Recent rows with optional status/channel filters, newest first (API).
  Result<std::vector<AlertRecord>> list_filtered(const std::optional<std::string>& status,
                                                 const std::optional<std::string>& channel_id,
                                                 std::size_t limit = 100) const;
  // Manual retry: moves a row back to pending with next_attempt_at_utc = now.
  Status requeue(std::int64_t id, std::string_view now_utc) const;
  // pending + failed_retryable rows (outbox_pending gauge).
  Result<int> count_pending() const;
  // Notifications (sent, pending or retrying 'alert' rows) for one camera/rule
  // created since `since_utc` (flood-control window, Section 6.12).
  Result<int> count_notifications_for_rule_since(std::string_view camera_id,
                                                 std::string_view rule_id,
                                                 std::string_view since_utc) const;
  // Maintenance: delete outbox rows created before the cutoff (90 days).
  Result<int> purge_older_than(std::string_view cutoff_utc) const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
