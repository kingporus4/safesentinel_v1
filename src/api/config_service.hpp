#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"
#include "store/config_repo.hpp"

namespace sentinel::api {

// Result of an apply/rollback/import attempt (Section 6.14).
struct ConfigApplyResult {
  bool ok = false;
  int version = 0;
  std::string source;  // ui | rollback | import | setup
  core::ErrorCode error_code = core::ErrorCode::ok;
  std::string error;
  nlohmann::ordered_json report = nlohmann::ordered_json::object();
};

// Configuration lifecycle service: draft storage, validation (schema +
// semantic + optional runtime hook), atomic hot-reload apply with versioned
// history, rollback, import/export, and redacted views. Secrets stay out of
// API responses and history payloads; redacted placeholders coming back from
// the UI are restored from the current effective configuration before
// validation/apply.
class ConfigService {
 public:
  struct Options {
    std::filesystem::path config_path;  // site config file updated on apply
    std::filesystem::path data_dir;     // configs/active.json, draft, history/
    // Runtime hot-reload hook. Must validate/load models and switch state
    // atomically; returning an error must leave the running runtime
    // untouched. Empty = persist only (unit tests / CLI validation).
    std::function<core::Status(const nlohmann::json&)> apply_fn;
    // Optional extra validation hook (e.g. runtime-specific parse checks).
    std::function<core::Status(const nlohmann::json&)> validate_fn;
    std::function<std::int64_t()> now_utc_ms;
  };

  ConfigService(store::ConfigRepo& repo, Options options);

  // Records version 1 for an already-validated startup configuration when no
  // history exists yet; refreshes configs/active.json. Returns the version.
  core::Result<int> initialize(const nlohmann::json& initial_document);

  [[nodiscard]] int version() const;
  [[nodiscard]] nlohmann::json effective_document() const;
  [[nodiscard]] nlohmann::json effective_redacted() const;
  [[nodiscard]] std::string export_redacted_text() const;

  // Validates schema + semantic rules (+ validate_fn when configured).
  // Returns the JSON report {ok, errors:[{path,code,message}], warnings:[...]}.
  [[nodiscard]] core::Result<nlohmann::ordered_json> validate(
      const nlohmann::json& document) const;

  // Draft lifecycle (stored at <data>/configs/draft.json, unredacted).
  [[nodiscard]] std::optional<nlohmann::json> draft() const;
  core::Status save_draft(const nlohmann::json& document);
  core::Status clear_draft();

  // Validates, hot-reloads and persists a new version (incrementing
  // config_version). Clears the draft on success.
  ConfigApplyResult apply(const nlohmann::json& document, std::string_view actor,
                          std::string_view source, std::string_view note = {});

  // Re-applies a previous version as a new version (source "rollback").
  ConfigApplyResult rollback(int target_version, std::string_view actor);

  // Import = apply with source "import".
  ConfigApplyResult import_config(const nlohmann::json& document, std::string_view actor);

  [[nodiscard]] core::Result<std::vector<store::ConfigVersionRecord>> history(
      std::size_t limit = 100) const;

 private:
  std::int64_t now_ms() const;
  static nlohmann::json restore_redacted_secrets(const nlohmann::json& candidate,
                                                 const nlohmann::json& current);
  static nlohmann::json redact_copy(const nlohmann::json& document);
  std::filesystem::path history_file(int version) const;
  ConfigApplyResult reject_validation(const core::Status& failure) const;
  ConfigApplyResult apply_locked(const nlohmann::json& candidate, std::string_view actor,
                                 std::string_view source, std::string_view note);

  store::ConfigRepo* repo_;
  Options options_;
  std::function<std::int64_t()> now_ms_;
  mutable std::mutex mutex_;
  nlohmann::json current_document_;
  nlohmann::json current_redacted_;
  int version_ = 0;
};

}  // namespace sentinel::api
