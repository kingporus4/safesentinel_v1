#include "core/logging.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "core/time.hpp"

namespace {

using sentinel::core::LogLevel;
using sentinel::core::Logger;

class TempLogDir {
 public:
  explicit TempLogDir(const std::string& tag) {
    const auto stamp = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("sentinel_" + tag + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path_);
  }
  ~TempLogDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  TempLogDir(const TempLogDir&) = delete;
  TempLogDir& operator=(const TempLogDir&) = delete;

  const std::filesystem::path& path() const { return path_; }
  std::filesystem::path file() const { return path_ / "sentinel.log"; }

 private:
  std::filesystem::path path_;
};

std::vector<std::string> read_lines(const std::filesystem::path& file) {
  std::ifstream stream(file);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(stream, line)) {
    lines.push_back(line);
  }
  return lines;
}

}  // namespace

TEST(LoggingTest, LevelNamesRoundTrip) {
  LogLevel level = LogLevel::trace;
  EXPECT_TRUE(sentinel::core::parse_log_level("WARN", level));
  EXPECT_EQ(level, LogLevel::warn);
  EXPECT_EQ(sentinel::core::to_string(level), "warn");
  EXPECT_TRUE(sentinel::core::parse_log_level("warning", level));
  EXPECT_EQ(level, LogLevel::warn);
  EXPECT_TRUE(sentinel::core::parse_log_level("debug", level));
  EXPECT_EQ(level, LogLevel::debug);
  EXPECT_FALSE(sentinel::core::parse_log_level("verbose", level));
  EXPECT_EQ(sentinel::core::to_string(LogLevel::critical), "critical");
}

TEST(LoggingTest, WritesStructuredJsonLines) {
  TempLogDir dir("logging_basic");
  {
    Logger logger(Logger::Options{dir.path().string(), "sentinel.log",
                                  Logger::Options{}.max_file_bytes, 10, false, LogLevel::info});
    logger.info("stream", "camera connected",
                {{"camera_id", "cam_1"},
                 {"event_id", "evt_abc"},
                 {"error_code", "none"},
                 {"reconnects", 2},
                 {"rtsp_url", "rtsp://admin:pw@10.0.0.5/live"},
                 {"password", "hunter2"}});
    logger.warn("store", "slow query");
    logger.flush();
  }

  const auto lines = read_lines(dir.file());
  ASSERT_EQ(lines.size(), 2U);

  const nlohmann::json first = nlohmann::json::parse(lines[0]);
  ASSERT_TRUE(first.at("ts").is_string());
  EXPECT_TRUE(sentinel::core::parse_utc_ms(first.at("ts").get<std::string>()).ok());
  EXPECT_EQ(first.at("level"), "info");
  EXPECT_EQ(first.at("component"), "stream");
  EXPECT_EQ(first.at("camera_id"), "cam_1");
  EXPECT_EQ(first.at("event_id"), "evt_abc");
  EXPECT_EQ(first.at("error_code"), "none");
  EXPECT_FALSE(first.at("thread").get<std::string>().empty());
  EXPECT_EQ(first.at("message"), "camera connected");
  EXPECT_EQ(first.at("reconnects"), 2);
  EXPECT_EQ(first.at("rtsp_url"), "rtsp://***REDACTED***@10.0.0.5/live");
  EXPECT_EQ(first.at("password"), "***REDACTED***");

  const nlohmann::json second = nlohmann::json::parse(lines[1]);
  EXPECT_EQ(second.at("level"), "warn");
  EXPECT_EQ(second.at("component"), "store");
  EXPECT_EQ(second.at("camera_id"), "");
  EXPECT_EQ(second.at("message"), "slow query");
}

TEST(LoggingTest, AppliesDefaultAndPerComponentLevels) {
  TempLogDir dir("logging_levels");
  {
    Logger logger(Logger::Options{dir.path().string(), "sentinel.log",
                                  Logger::Options{}.max_file_bytes, 10, false, LogLevel::info});
    logger.debug("stream", "hidden debug");
    logger.set_component_level("noisy", LogLevel::warn);
    logger.info("noisy", "hidden noisy info");
    logger.warn("noisy", "visible noisy warn");
    logger.set_default_level(LogLevel::debug);
    logger.debug("stream", "visible debug");
    logger.flush();
  }
  const auto lines = read_lines(dir.file());
  ASSERT_EQ(lines.size(), 2U);
  EXPECT_EQ(nlohmann::json::parse(lines[0]).at("message"), "visible noisy warn");
  EXPECT_EQ(nlohmann::json::parse(lines[1]).at("message"), "visible debug");
}

TEST(LoggingTest, RedactsMessageTextAndNestedFields) {
  TempLogDir dir("logging_redact");
  {
    Logger logger(Logger::Options{dir.path().string(), "sentinel.log",
                                  Logger::Options{}.max_file_bytes, 10, false, LogLevel::info});
    logger.error("alert", "send failed for rtsp://admin:pw@cam/live token=abc123",
                 {{"payload", {{"api_key", "SECRET"}, {"note", "bot123:abcdefghij"}}},
                  {"nested", nlohmann::json::array({nlohmann::json{{"secret", "s3cr3t"}}})}});
    logger.flush();
  }
  const auto lines = read_lines(dir.file());
  ASSERT_EQ(lines.size(), 1U);
  const nlohmann::json record = nlohmann::json::parse(lines[0]);
  const std::string message = record.at("message").get<std::string>();
  EXPECT_EQ(message.find("pw"), std::string::npos);
  EXPECT_EQ(message.find("abc123"), std::string::npos);
  EXPECT_NE(message.find("rtsp://***REDACTED***@cam/live"), std::string::npos);
  EXPECT_EQ(record.at("payload").at("api_key"), "***REDACTED***");
  EXPECT_EQ(record.at("payload").at("note"), "***REDACTED***");
  EXPECT_EQ(record.at("nested").at(0).at("secret"), "***REDACTED***");
}

TEST(LoggingTest, RotatesFilesWhenSizeLimitReached) {
  TempLogDir dir("logging_rotate");
  {
    Logger logger(Logger::Options{dir.path().string(), "sentinel.log", 256, 3, false, LogLevel::info});
    for (int i = 0; i < 40; ++i) {
      logger.info("stream", "rotation test record number " + std::to_string(i));
    }
    logger.flush();
  }
  EXPECT_TRUE(std::filesystem::exists(dir.path() / "sentinel.log"));
  EXPECT_TRUE(std::filesystem::exists(dir.path() / "sentinel.1.log"));
  EXPECT_TRUE(std::filesystem::exists(dir.path() / "sentinel.2.log"));
  EXPECT_FALSE(std::filesystem::exists(dir.path() / "sentinel.3.log"));
  for (const auto& line : read_lines(dir.path() / "sentinel.log")) {
    nlohmann::json parsed;
    EXPECT_NO_THROW(parsed = nlohmann::json::parse(line));
    EXPECT_TRUE(parsed.is_object());
  }
}

TEST(LoggingTest, RejectsConfigurationWithoutSinks) {
  EXPECT_THROW(Logger(Logger::Options{"", "sentinel.log", 1024, 2, false, LogLevel::info}),
               std::runtime_error);
}

TEST(LoggingTest, FormatRecordOverridesReservedFieldNames) {
  const std::string line = Logger::format_record(
      LogLevel::info, "core", "hello",
      {{"level", "bogus"}, {"ts", "bogus"}, {"camera_id", "cam_9"}, {"zone_id", "z1"}});
  const nlohmann::json record = nlohmann::json::parse(line);
  EXPECT_EQ(record.at("level"), "info");
  EXPECT_TRUE(sentinel::core::parse_utc_ms(record.at("ts").get<std::string>()).ok());
  EXPECT_EQ(record.at("camera_id"), "cam_9");
  EXPECT_EQ(record.at("zone_id"), "z1");
}
