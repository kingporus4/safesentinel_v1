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
  // Events started before `started_before_utc` that still reference a snapshot
  // or clip file (retention purge), oldest first.
  Result<std::vector<EventRecord>> list_with_evidence_before(std::string_view started_before_utc,
                                                              std::size_t limit = 1000) const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
