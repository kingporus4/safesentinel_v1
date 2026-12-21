#include "store/health_repo.hpp"

#include <string>
#include <utility>

namespace sentinel::store {
namespace {

constexpr const char* kUpsertSql =
    "INSERT INTO camera_health("
    "camera_id, state, last_frame_utc, last_frame_mono_ms, actual_analysis_fps, "
    "reconnects, last_error, updated_at_utc) "
    "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8) "
    "ON CONFLICT(camera_id) DO UPDATE SET "
    "state = excluded.state, "
    "last_frame_utc = excluded.last_frame_utc, "
    "last_frame_mono_ms = excluded.last_frame_mono_ms, "
    "actual_analysis_fps = excluded.actual_analysis_fps, "
    "reconnects = excluded.reconnects, "
    "last_error = excluded.last_error, "
    "updated_at_utc = excluded.updated_at_utc";

constexpr const char* kSelectColumns =
    "camera_id, state, last_frame_utc, last_frame_mono_ms, actual_analysis_fps, "
    "reconnects, last_error, updated_at_utc";

void bind_optional_text(Statement& statement, int index, const std::optional<std::string>& value) {
  if (value.has_value() && !value->empty()) {
    statement.bind(index, std::string_view(*value));
  } else {
    statement.bind_null(index);
  }
}

CameraHealthRow read_row(const Statement& statement) {
  CameraHealthRow row;
  row.camera_id = statement.column_text(0);
  row.state = statement.column_text(1);
  if (!statement.column_is_null(2)) {
    row.last_frame_utc = statement.column_text(2);
  }
  if (!statement.column_is_null(3)) {
    row.last_frame_mono_ms = statement.column_int64(3);
  }
  if (!statement.column_is_null(4)) {
    row.actual_analysis_fps = statement.column_double(4);
  }
  row.reconnects = statement.column_int64(5);
  if (!statement.column_is_null(6)) {
    row.last_error = statement.column_text(6);
  }
  row.updated_at_utc = statement.column_text(7);
  return row;
}

}  // namespace

Status HealthRepo::upsert(const CameraHealthRow& row) const {
  if (!db_->is_open()) {
    return Status::error(ErrorCode::db_error, "database connection is not open", "health_repo");
  }
  if (row.camera_id.empty()) {
    return Status::error(ErrorCode::invalid_argument, "camera_id must not be empty",
                         "health_repo");
  }
  if (row.state.empty()) {
    return Status::error(ErrorCode::invalid_argument, "state must not be empty", "health_repo");
  }
  Result<Statement> statement = db_->prepare(kUpsertSql);
  if (!statement) {
    return Status::error(statement.error().code, statement.error().message,
                         statement.error().context);
  }
  Statement& stmt = statement.value();
  stmt.bind(1, row.camera_id);
  stmt.bind(2, row.state);
  bind_optional_text(stmt, 3, row.last_frame_utc);
  if (row.last_frame_mono_ms.has_value()) {
    stmt.bind(4, *row.last_frame_mono_ms);
  } else {
    stmt.bind_null(4);
  }
  if (row.actual_analysis_fps.has_value()) {
    stmt.bind(5, *row.actual_analysis_fps);
  } else {
    stmt.bind_null(5);
  }
  stmt.bind(6, row.reconnects);
  bind_optional_text(stmt, 7, row.last_error);
  stmt.bind(8, row.updated_at_utc);
  bool has_row = false;
  return stmt.step(has_row);
}

Result<std::optional<CameraHealthRow>> HealthRepo::get(std::string_view camera_id) const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "health_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kSelectColumns +
                   " FROM camera_health WHERE camera_id = ?1");
  if (!statement) {
    return statement.error();
  }
  statement.value().bind(1, camera_id);
  bool has_row = false;
  Status stepped = statement.value().step(has_row);
  if (!stepped) {
    return stepped.error();
  }
  if (!has_row) {
    return std::optional<CameraHealthRow>{};
  }
  return std::optional<CameraHealthRow>{read_row(statement.value())};
}

Result<std::vector<CameraHealthRow>> HealthRepo::list() const {
  if (!db_->is_open()) {
    return Error{ErrorCode::db_error, "database connection is not open", "health_repo"};
  }
  Result<Statement> statement =
      db_->prepare(std::string("SELECT ") + kSelectColumns +
                   " FROM camera_health ORDER BY camera_id ASC");
  if (!statement) {
    return statement.error();
  }
  std::vector<CameraHealthRow> rows;
  for (;;) {
    bool has_row = false;
    Status stepped = statement.value().step(has_row);
    if (!stepped) {
      return stepped.error();
    }
    if (!has_row) {
      break;
    }
    rows.push_back(read_row(statement.value()));
  }
  return rows;
}

}  // namespace sentinel::store
