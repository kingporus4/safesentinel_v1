#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// Row of the system_events table (SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4):
// operational notices surfaced in the UI (crash recovery, disk watermarks,
// encoder problems, ...).
struct SystemEventRecord {
  std::string ts_utc;
  std::string level;      // info | warn | error | critical
  std::string component;  // evidence | alert | app | ...
  std::string code;       // stable machine-readable code
  std::string message;
  std::optional<std::string> detail_json;
};

class SystemEventRepo {
 public:
  explicit SystemEventRepo(Database& db) : db_(&db) {}

  Status insert(const SystemEventRecord& record) const;
  Result<std::vector<SystemEventRecord>> list_recent(std::size_t limit = 100) const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
