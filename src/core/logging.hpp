#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace sentinel::core {

enum class LogLevel { trace = 0, debug = 1, info = 2, warn = 3, error = 4, critical = 5 };

// Canonical lowercase name: "trace", "debug", "info", "warn", "error", "critical".
std::string_view to_string(LogLevel level) noexcept;

// Case-insensitive parse; returns false for unknown names.
bool parse_log_level(std::string_view text, LogLevel& out) noexcept;

// Structured JSON-lines logger (Section 6.16):
//   {"ts":"...Z","level":"info","component":"...","camera_id":"","event_id":"",
//    "thread":"...","message":"...","error_code":"", ...extra fields}
// Rotating file sink (10 MB x 10 by default) plus optional console sink.
// Every message and field value passes through secret redaction before it is
// written; sensitive field keys are replaced wholesale.
class Logger {
 public:
  struct Options {
    std::string log_dir;  // empty = no file sink
    std::string file_name = "sentinel.log";
    std::size_t max_file_bytes = 10 * 1024 * 1024;
    std::size_t max_files = 10;  // total files retained, including the active one
    bool console = true;
    LogLevel default_level = LogLevel::info;
  };

  // Throws std::runtime_error when no sink is configured or a sink cannot be
  // opened/created.
  explicit Logger(const Options& options);
  ~Logger();

  Logger(const Logger&) = delete;
  Logger& operator=(const Logger&) = delete;
  Logger(Logger&&) = delete;
  Logger& operator=(Logger&&) = delete;

  void set_default_level(LogLevel level);
  void set_component_level(std::string_view component, LogLevel level);
  void clear_component_levels();

  [[nodiscard]] bool enabled(LogLevel level, std::string_view component) const;

  void log(LogLevel level, std::string_view component, std::string_view message,
           const nlohmann::json& fields = nlohmann::json::object());

  void trace(std::string_view component, std::string_view message,
             const nlohmann::json& fields = nlohmann::json::object());
  void debug(std::string_view component, std::string_view message,
             const nlohmann::json& fields = nlohmann::json::object());
  void info(std::string_view component, std::string_view message,
            const nlohmann::json& fields = nlohmann::json::object());
  void warn(std::string_view component, std::string_view message,
            const nlohmann::json& fields = nlohmann::json::object());
  void error(std::string_view component, std::string_view message,
             const nlohmann::json& fields = nlohmann::json::object());
  void critical(std::string_view component, std::string_view message,
                const nlohmann::json& fields = nlohmann::json::object());

  void flush();

  // Renders one JSON line (with redaction applied). Exposed for diagnostics
  // and tests; `ts` uses the current UTC time.
  static std::string format_record(LogLevel level, std::string_view component,
                                   std::string_view message,
                                   const nlohmann::json& fields = nlohmann::json::object());

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::core
