#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// One camera_health row (SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4). Optional
// fields map to SQL NULL.
struct CameraHealthRow {
  std::string camera_id;
  std::string state;  // connecting|streaming|reconnecting|failed_auth|stopped|failed
  std::optional<std::string> last_frame_utc;
  std::optional<std::int64_t> last_frame_mono_ms;
  std::optional<double> actual_analysis_fps;
  std::int64_t reconnects = 0;
  std::optional<std::string> last_error;
  std::string updated_at_utc;
};

// HealthRepo: read/write access to the camera_health table. The caller owns
// the Database connection and must have applied the schema migrations.
class HealthRepo {
 public:
  explicit HealthRepo(Database& db) : db_(&db) {}

  // Inserts or replaces the current health snapshot for one camera. The
  // snapshot write is a single UPSERT statement (atomic in SQLite).
  Status upsert(const CameraHealthRow& row) const;

  // Returns the row for `camera_id`, or std::nullopt when no row exists.
  Result<std::optional<CameraHealthRow>> get(std::string_view camera_id) const;

  // Returns all rows ordered by camera_id.
  Result<std::vector<CameraHealthRow>> list() const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
