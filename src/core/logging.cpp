#include "core/logging.hpp"

#include <cctype>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <spdlog/logger.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include "core/redact.hpp"
#include "core/time.hpp"

namespace sentinel::core {
namespace {

spdlog::level::level_enum to_spdlog_level(LogLevel level) noexcept {
  return static_cast<spdlog::level::level_enum>(static_cast<int>(level));
}

std::string current_thread_id() {
  return std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
}

}  // namespace

std::string_view to_string(LogLevel level) noexcept {
  switch (level) {
    case LogLevel::trace:
      return "trace";
    case LogLevel::debug:
      return "debug";
    case LogLevel::info:
      return "info";
    case LogLevel::warn:
      return "warn";
    case LogLevel::error:
      return "error";
    case LogLevel::critical:
      return "critical";
  }
  return "info";
}

bool parse_log_level(std::string_view text, LogLevel& out) noexcept {
  std::string lowered;
  lowered.reserve(text.size());
  for (const char c : text) {
    lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  if (lowered == "trace") {
    out = LogLevel::trace;
  } else if (lowered == "debug") {
    out = LogLevel::debug;
  } else if (lowered == "info") {
    out = LogLevel::info;
  } else if (lowered == "warn" || lowered == "warning") {
    out = LogLevel::warn;
  } else if (lowered == "error") {
    out = LogLevel::error;
  } else if (lowered == "critical") {
    out = LogLevel::critical;
  } else {
    return false;
  }
  return true;
}

struct Logger::Impl {
  Options options;
  std::shared_ptr<spdlog::logger> sink;
  mutable std::mutex level_mutex;
  LogLevel default_level = LogLevel::info;
  std::map<std::string, LogLevel, std::less<>> component_levels;
};

Logger::Logger(const Options& options) : impl_(std::make_unique<Impl>()) {
  impl_->options = options;
  impl_->default_level = options.default_level;

  std::vector<spdlog::sink_ptr> sinks;
  if (options.console) {
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_sink_mt>());
  }
  if (!options.log_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(options.log_dir, ec);
    if (ec) {
      throw std::runtime_error("cannot create log directory '" + options.log_dir +
                               "': " + ec.message());
    }
    const std::filesystem::path log_path = std::filesystem::path(options.log_dir) / options.file_name;
    // spdlog's max_files counts rotated backups only; Options::max_files counts
    // all files including the active one, so translate to backups = total - 1.
    const std::size_t backups = options.max_files > 0 ? options.max_files - 1 : 0;
    try {
      sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
          log_path.string(), options.max_file_bytes, backups));
    } catch (const std::exception& error) {
      throw std::runtime_error("cannot open log file '" + log_path.string() + "': " + error.what());
    }
  }
  if (sinks.empty()) {
    throw std::runtime_error("logger requires at least one sink (console or file)");
  }

  impl_->sink = std::make_shared<spdlog::logger>("sentinel", sinks.begin(), sinks.end());
  impl_->sink->set_pattern("%v");
  impl_->sink->set_level(spdlog::level::trace);
  // Flush info and above immediately so a hard kill or crash still leaves the
  // latest lifecycle and failure records on disk; debug/trace stay buffered.
  impl_->sink->flush_on(spdlog::level::info);
}

Logger::~Logger() {
  if (impl_ && impl_->sink) {
    try {
      impl_->sink->flush();
    } catch (...) {
      // Destructors must not throw.
    }
  }
}

void Logger::set_default_level(LogLevel level) {
  std::lock_guard<std::mutex> lock(impl_->level_mutex);
  impl_->default_level = level;
}

void Logger::set_component_level(std::string_view component, LogLevel level) {
  std::lock_guard<std::mutex> lock(impl_->level_mutex);
  impl_->component_levels[std::string(component)] = level;
}

void Logger::clear_component_levels() {
  std::lock_guard<std::mutex> lock(impl_->level_mutex);
  impl_->component_levels.clear();
}

bool Logger::enabled(LogLevel level, std::string_view component) const {
  std::lock_guard<std::mutex> lock(impl_->level_mutex);
  const auto it = impl_->component_levels.find(component);
  const LogLevel threshold = it == impl_->component_levels.end() ? impl_->default_level : it->second;
  return static_cast<int>(level) >= static_cast<int>(threshold);
}

std::string Logger::format_record(LogLevel level, std::string_view component,
                                  std::string_view message, const nlohmann::json& fields) {
  nlohmann::json redacted;
  if (fields.is_object()) {
    redacted = fields;
  } else if (fields.is_null()) {
    redacted = nlohmann::json::object();
  } else {
    redacted = nlohmann::json::object();
    redacted["fields"] = fields;
  }
  redact::json_in_place(redacted);

  auto take_string = [&redacted](const char* key) {
    std::string value;
    const auto it = redacted.find(key);
    if (it != redacted.end()) {
      if (it->is_string()) {
        value = it->get<std::string>();
      } else if (!it->is_null()) {
        value = it->dump();
      }
      redacted.erase(it);
    }
    return value;
  };

  const std::string camera_id = take_string("camera_id");
  const std::string event_id = take_string("event_id");
  const std::string error_code = take_string("error_code");

  static constexpr const char* kReservedKeys[] = {"ts",       "level", "component",
                                                  "thread",   "message", "camera_id",
                                                  "event_id", "error_code"};
  for (const char* reserved : kReservedKeys) {
    redacted.erase(reserved);
  }

  nlohmann::ordered_json record = nlohmann::ordered_json::object();
  record["ts"] = format_utc_ms(utc_now_ms());
  record["level"] = std::string(to_string(level));
  record["component"] = std::string(component);
  record["camera_id"] = camera_id;
  record["event_id"] = event_id;
  record["thread"] = current_thread_id();
  record["message"] = redact::text(message);
  record["error_code"] = error_code;
  for (auto it = redacted.begin(); it != redacted.end(); ++it) {
    record[it.key()] = *it;
  }
  return record.dump();
}

void Logger::log(LogLevel level, std::string_view component, std::string_view message,
                 const nlohmann::json& fields) {
  if (!enabled(level, component)) {
    return;
  }
  const std::string line = format_record(level, component, message, fields);
  impl_->sink->log(to_spdlog_level(level), "{}", line);
}

void Logger::trace(std::string_view component, std::string_view message,
                   const nlohmann::json& fields) {
  log(LogLevel::trace, component, message, fields);
}

void Logger::debug(std::string_view component, std::string_view message,
                   const nlohmann::json& fields) {
  log(LogLevel::debug, component, message, fields);
}

void Logger::info(std::string_view component, std::string_view message,
                  const nlohmann::json& fields) {
  log(LogLevel::info, component, message, fields);
}

void Logger::warn(std::string_view component, std::string_view message,
                  const nlohmann::json& fields) {
  log(LogLevel::warn, component, message, fields);
}

void Logger::error(std::string_view component, std::string_view message,
                   const nlohmann::json& fields) {
  log(LogLevel::error, component, message, fields);
}

void Logger::critical(std::string_view component, std::string_view message,
                      const nlohmann::json& fields) {
  log(LogLevel::critical, component, message, fields);
}

void Logger::flush() {
  if (impl_ && impl_->sink) {
    impl_->sink->flush();
  }
}

}  // namespace sentinel::core
