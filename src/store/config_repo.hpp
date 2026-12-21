#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"
#include "store/sqlite.hpp"

namespace sentinel::store {

// Row of config_history (Section 7.4): one applied configuration version.
// config_json is the redacted effective configuration.
struct ConfigVersionRecord {
  int version = 0;
  std::string applied_at_utc;
  std::string actor;
  std::string source;  // file | ui | rollback | import | setup
  std::string config_json;
  std::optional<std::string> note;
};

// ConfigRepo: config_history and settings key/value persistence for the
// configuration lifecycle service (Section 6.14).
class ConfigRepo {
 public:
  explicit ConfigRepo(Database& db) : db_(&db) {}

  Result<int> latest_version() const;
  Status insert_history(const ConfigVersionRecord& record) const;
  // Newest first; config_json is omitted (empty) from list entries.
  Result<std::vector<ConfigVersionRecord>> list_history(std::size_t limit = 100) const;
  Result<std::optional<ConfigVersionRecord>> get_history(int version) const;

  Result<std::optional<std::string>> get_setting(std::string_view key) const;
  Status set_setting(std::string_view key, std::string_view value_json,
                     std::string_view updated_at_utc) const;

 private:
  Database* db_;
};

}  // namespace sentinel::store
