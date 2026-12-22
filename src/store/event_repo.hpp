#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// Row of the events table (SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4). Optional
// fields map to SQL NULL.
struct EventRecord {
  std::string id;
  std::string camera_id;
  std::optional<std::string> zone_id;
  std::string rule_id;
  std::string rule_name;
  std::string rule_type;
  std::string severity;                 // low | medium | high | critical
  std::string event_state = "active";   // active | closed
  std::string operator_status = "unreviewed";
  std::optional<double> score;
  std::optional<std::string> reason;
  std::string started_at_utc;
  std::optional<std::string> closed_at_utc;
  std::optional<std::string> subjects_json;
  std::optional<std::string> metrics_json;
  std::optional<std::string> verification_json;
  std::optional<std::string> model_id;
  std::optional<std::int64_t> config_version;
  std::string created_at_utc;
  std::string updated_at_utc;
  std::optional<std::string> started_at_local;
  // Evidence paths are stored relative to the data directory with forward
  // slashes, e.g. "snapshots/2026/12/21/<event_id>.jpg".
  std::optional<std::string> snapshot_path;
  std::optional<std::string> clip_path;
  std::string clip_status = "pending";
  bool notified = false;
  std::optional<std::string> acknowledged_at_utc;
  std::optional<std::string> acknowledged_by;
};

// EventRepo: persistence for rule-engine events and their evidence/alert state.
// The caller owns the Database connection and must have applied the schema
// migrations.
class EventRepo {
 public:
  explicit EventRepo(Database& db) : db_(&db) {}

  Status insert(const EventRecord& record) const;

  // Updates the progress fields of an event (ACTIVE metrics updates); returns
  // not_found when the event id does not exist.
  Status update_progress(std::string_view id, std::string_view severity,
                         std::optional<double> score, const std::string& reason,
                         const std::string& metrics_json, const std::string& subjects_json,
                         std::string_view updated_at_utc) const;

  // Marks an event closed (event_state='closed', closed_at_utc, updated_at_utc).
  Status close(std::string_view id, std::string_view closed_at_utc) const;

  // Evidence Service hooks (Phase 4).
  Status set_snapshot_path(std::string_view id, std::string_view snapshot_path,
                           std::string_view updated_at_utc) const;
  // Sets clip_status and clip_path (nullopt clears the path).
  Status set_clip_result(std::string_view id, std::string_view clip_status,
                         const std::optional<std::string>& clip_path,
                         std::string_view updated_at_utc) const;
  // Retention / disk-pressure purge: clears stored file pointers.
  Status clear_evidence_paths(std::string_view id, bool clear_snapshot, bool clear_clip,
                              std::string_view updated_at_utc) const;
  Status set_notified(std::string_view id, bool notified, std::string_view updated_at_utc) const;
  // Stores the optional VLM verification result JSON (Phase 6).
  Status set_verification(std::string_view id, std::string_view verification_json,
                          std::string_view updated_at_utc) const;

  // Startup recovery (Section 10.3). Returns the number of affected rows.
  // close_active_events: active -> closed with closed_at_utc = previous
  // updated_at_utc.
  Result<int> close_active_events(std::string_view updated_at_utc) const;
  // mark_interrupted_clips: pending clips without a finalized clip path are
  // marked failed.
  Result<int> mark_interrupted_clips(std::string_view updated_at_utc) const;

  Result<std::optional<EventRecord>> get(std::string_view id) const;
  Result<std::vector<EventRecord>> list_by_camera(std::string_view camera_id,
                                                  std::size_t limit = 100) const;
  Result<std::vector<EventRecord>> list_active() const;
  // Events that still hold a clip path, ordered for disk-pressure purge:
  // low severity first, then oldest first.
  Result<std::vector<EventRecord>> list_events_with_clip() const;
  // Events that still hold a snapshot path, ordered for disk-pressure purge:
  // low severity first, then oldest first.
  Result<std::vector<EventRecord>> list_events_with_snapshot() const;
  // Events started before `started_before_utc` that still reference a snapshot
  // or clip file (retention purge), oldest first.
  Result<std::vector<EventRecord>> list_with_evidence_before(std::string_view started_before_utc,
                                                              std::size_t limit = 1000) const;

  // --- Phase 5 API support -------------------------------------------------
  // Updates operator_status and optionally sets the acknowledgement fields
  // (COALESCE keeps existing values when nullopt). Returns not_found if absent.
  Status set_operator_status(std::string_view id, std::string_view operator_status,
                             const std::optional<std::string>& acknowledged_at_utc,
                             const std::optional<std::string>& acknowledged_by,
                             std::string_view updated_at_utc) const;

  // Event feedback (operator verdicts, Guard Co-Pilot actions).
  Status insert_feedback(const struct EventFeedbackRecord& record) const;
  Result<std::vector<struct EventFeedbackRecord>> list_feedback(
      std::string_view event_id) const;

  // Filtered, paginated event listing (Section 18.2 GET /api/events).
  Result<std::vector<EventRecord>> list_filtered(const struct EventQuery& query) const;
  Result<int> count_filtered(const struct EventQuery& query) const;
  // Events started within [from_utc, to_utc], oldest first (shift summaries).
  Result<std::vector<EventRecord>> list_started_between(std::string_view from_utc,
                                                        std::string_view to_utc,
                                                        std::size_t limit = 1000) const;
  // Dashboard counts: totals, severity/rule breakdown and per-day buckets for
  // the last `days` UTC days ending at `now_utc`.
  Result<struct EventStats> stats(int days, std::string_view now_utc) const;

 private:
  Database* db_;
};

// Row of event_feedback.
struct EventFeedbackRecord {
  std::int64_t id = 0;
  std::string event_id;
  std::string verdict;  // confirmed | false_positive | authorized | uncertain
  std::optional<std::string> note;
  std::string actor;
  std::string created_at_utc;
};

// Filters for GET /api/events. Text bounds compare ISO-8601 UTC timestamps.
struct EventQuery {
  std::optional<std::string> camera_id;
  std::optional<std::string> zone_id;
  std::optional<std::string> rule_id;
  std::optional<std::string> severity;
  std::optional<std::string> event_state;
  std::optional<std::string> operator_status;
  std::optional<std::string> from_utc;
  std::optional<std::string> to_utc;
  std::size_t limit = 50;
  std::size_t offset = 0;
};

struct EventStats {
  int total = 0;
  int active = 0;
  int unreviewed = 0;
  int since_days = 7;
  std::map<std::string, int> by_severity;
  std::vector<std::pair<std::string, int>> by_rule;
  std::vector<std::pair<std::string, int>> by_day;  // "YYYY-MM-DD", oldest first
};

}  // namespace sentinel::store
