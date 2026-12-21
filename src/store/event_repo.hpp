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
// fields map to SQL NULL. clip_status/notified use their schema defaults until
// the evidence and alert phases update them.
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
};

// EventRepo: persistence for rule-engine events. The caller owns the Database
// connection and must have applied the schema migrations.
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

  Result<std::optional<EventRecord>> get(std::string_view id) const;
  Result<std::vector<EventRecord>> list_by_camera(std::string_view camera_id,
                                                  std::size_t limit = 100) const;
  Result<std::vector<EventRecord>> list_active() const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
