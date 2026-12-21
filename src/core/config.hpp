#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/result.hpp"

namespace sentinel::core::config {

// Upper bound for a site configuration document read from disk.
inline constexpr std::size_t kMaxConfigBytes = 2U * 1024U * 1024U;

// Draft-07 JSON Schema text embedded at build time from
// configs/schemas/site-config.schema.json.
std::string_view builtin_schema_text();

struct ValidationIssue {
  std::string path;     // JSON Pointer to the offending value ("" = document root).
  std::string code;     // Stable machine-readable issue code.
  std::string message;  // Human-readable explanation.
};

struct ValidationReport {
  std::vector<ValidationIssue> errors;
  std::vector<ValidationIssue> warnings;

  [[nodiscard]] bool ok() const noexcept { return errors.empty(); }
  [[nodiscard]] std::size_t error_count() const noexcept { return errors.size(); }
  [[nodiscard]] std::size_t warning_count() const noexcept { return warnings.size(); }

  void add_error(std::string path, std::string code, std::string message);
  void add_warning(std::string path, std::string code, std::string message);
};

// {"ok": bool, "errors": [{path, code, message}], "warnings": [{path, code, message}]}
nlohmann::ordered_json report_to_json(const ValidationReport& report);

// Strict JSON parse (no comments, no trailing tokens).
Result<nlohmann::json> parse_json(std::string_view json_text,
                                  std::string_view source_label = "config");

// Reads a UTF-8 text file of at most max_bytes bytes (strips a UTF-8 BOM).
Result<std::string> read_config_text(const std::filesystem::path& path,
                                     std::size_t max_bytes = kMaxConfigBytes);

// Draft-07 schema validation: shape, types, enums, patterns and numeric ranges.
ValidationReport validate_schema(const nlohmann::json& document);

// Semantic validation: unique ids, polygon geometry, cross references, schedule
// windows, rule directions and persistence sampling. Expects a schema-valid
// document (use validate() for untrusted input).
ValidationReport validate_semantics(const nlohmann::json& document);

// Schema validation followed by semantic validation (semantics run only when
// the schema passes).
ValidationReport validate(const nlohmann::json& document);

// Parse + full validation. On failure the Error carries the first issue in its
// message; the error code is parse_error or validation_error.
Result<nlohmann::json> parse_and_validate(std::string_view json_text,
                                          std::string_view source_label = "config");

// Read file + parse + full validation.
Result<nlohmann::json> load_and_validate(const std::filesystem::path& path);

}  // namespace sentinel::core::config
