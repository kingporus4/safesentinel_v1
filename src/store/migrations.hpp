#pragma once

#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// One forward-only schema migration embedded in the binary.
struct Migration {
  int version = 0;          // consecutive integers starting at 1
  std::string_view name;    // human-readable label for logs/diagnostics
  std::string_view sql;     // one or more statements, executed in a transaction
};

// Schema summary returned by migrate().
struct MigrationResult {
  int from_version = 0;
  int to_version = 0;
  int applied_count = 0;
};

// The schema migrations compiled into this binary. Version 1 is the locked v1
// schema (SYSTEM_ARCHITECTURE_AND_PLAN Section 7.4). The bookkeeping table
// `schema_migrations` is created and maintained by the migration runner.
const std::vector<Migration>& schema_migrations();

// Applies all pending migrations inside one transaction per migration. The
// runner is forward-only:
//   - duplicate or non-consecutive migration definitions are rejected before
//     touching the database (invalid_argument);
//   - a database created by a newer binary, or whose migration history is not a
//     contiguous sequence starting at 1, is rejected (db_error);
//   - a failed migration statement rolls back that migration completely and
//     leaves earlier migrations intact (db_error).
Result<MigrationResult> migrate(Database& db,
                                const std::vector<Migration>& migrations = schema_migrations());

// Highest applied schema version, or 0 when no migrations have been applied
// (also when the bookkeeping table does not exist yet).
Result<int> current_schema_version(const Database& db);

}  // namespace sentinel::store
