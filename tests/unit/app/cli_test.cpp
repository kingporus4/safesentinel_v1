#include "app/cli.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/config.hpp"
#include "core/result.hpp"

namespace {

using nlohmann::json;
using sentinel::app::CliOptions;
using sentinel::app::Command;
using sentinel::core::ErrorCode;

std::filesystem::path source_root() { return std::filesystem::path(SENTINEL_SOURCE_DIR); }

std::filesystem::path example_path() {
  return source_root() / "configs" / "sentinel.example.json";
}

json load_example() {
  auto result = sentinel::core::config::load_and_validate(example_path());
  if (!result) {
    ADD_FAILURE() << "cannot load example config: " << result.error().describe();
    return json::object();
  }
  return result.value();
}

class TempFile {
 public:
  TempFile(std::string_view name, std::string_view content) {
    path_ = std::filesystem::temp_directory_path() /
            (std::string("sentinel_cli_test_") + std::string(name));
    std::ofstream stream(path_, std::ios::binary | std::ios::trunc);
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    stream.close();
  }
  ~TempFile() {
    std::error_code ignored;
    std::filesystem::remove(path_, ignored);
  }
  TempFile(const TempFile&) = delete;
  TempFile& operator=(const TempFile&) = delete;

  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void expect_usage_error(const std::vector<std::string>& args, std::string_view message_part) {
  const auto parsed = sentinel::app::parse_cli(args);
  ASSERT_FALSE(parsed.ok()) << "expected a usage error containing '" << message_part << "'";
  EXPECT_EQ(parsed.error().code, ErrorCode::invalid_argument);
  EXPECT_NE(parsed.error().message.find(message_part), std::string::npos)
      << parsed.error().describe();
}

json parse_report(const std::string& text) {
  try {
    return json::parse(text);
  } catch (const std::exception& error) {
    ADD_FAILURE() << "report is not valid JSON: " << error.what() << "\n" << text;
    return json::object();
  }
}

}  // namespace

TEST(CliTest, DefaultsToRunCommand) {
  const auto parsed = sentinel::app::parse_cli({});
  ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
  const CliOptions& options = parsed.value();
  EXPECT_EQ(options.command, Command::run);
  EXPECT_EQ(options.config_path, std::filesystem::path("configs/sentinel.json"));
  EXPECT_EQ(options.data_dir, std::filesystem::path("data"));
  EXPECT_EQ(options.port, 8080);
  EXPECT_TRUE(options.config_to_validate.empty());
  EXPECT_TRUE(options.video_path.empty());
}

TEST(CliTest, ParsesRunOptionsInBothForms) {
  {
    const auto parsed = sentinel::app::parse_cli(
        {"--config", "site.json", "--data-dir", "var/data", "--port", "9090"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::run);
    EXPECT_EQ(parsed.value().config_path, std::filesystem::path("site.json"));
    EXPECT_EQ(parsed.value().data_dir, std::filesystem::path("var/data"));
    EXPECT_EQ(parsed.value().port, 9090);
  }
  {
    const auto parsed = sentinel::app::parse_cli(
        {"--config=site.json", "--data-dir=var/data", "--port=9090"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().config_path, std::filesystem::path("site.json"));
    EXPECT_EQ(parsed.value().data_dir, std::filesystem::path("var/data"));
    EXPECT_EQ(parsed.value().port, 9090);
  }
  {
    const auto low = sentinel::app::parse_cli({"--port", "1"});
    ASSERT_TRUE(low.ok()) << low.error().describe();
    EXPECT_EQ(low.value().port, 1);
    const auto high = sentinel::app::parse_cli({"--port=65535"});
    ASSERT_TRUE(high.ok()) << high.error().describe();
    EXPECT_EQ(high.value().port, 65535);
  }
}

TEST(CliTest, ParsesActionCommands) {
  {
    const auto parsed =
        sentinel::app::parse_cli({"--validate-config", "configs/sentinel.example.json"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::validate_config);
    EXPECT_EQ(parsed.value().config_to_validate,
              std::filesystem::path("configs/sentinel.example.json"));
    EXPECT_EQ(parsed.value().port, 8080);
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--validate-config=cfg.json"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::validate_config);
    EXPECT_EQ(parsed.value().config_to_validate, std::filesystem::path("cfg.json"));
  }
  {
    const auto parsed =
        sentinel::app::parse_cli({"--simulate-video", "sample.mp4", "--data-dir", "sim-data"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::simulate_video);
    EXPECT_EQ(parsed.value().video_path, std::filesystem::path("sample.mp4"));
    EXPECT_EQ(parsed.value().data_dir, std::filesystem::path("sim-data"));
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--diagnostics"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::diagnostics);
  }
}

TEST(CliTest, ParsesHelpAndVersion) {
  for (const std::string flag : {"-h", "--help"}) {
    const auto parsed = sentinel::app::parse_cli({flag});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::show_help);
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--config", "ignored.json", "--help"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::show_help);
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--version"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::show_version);
  }
  expect_usage_error({"--version", "--config", "site.json"}, "cannot be combined");
  expect_usage_error({"--version", "--diagnostics"}, "cannot be combined");
}

TEST(CliTest, ParsesDesktopShellOptions) {
  {
    const auto parsed = sentinel::app::parse_cli({"--attach", "http://127.0.0.1:8080", "--kiosk"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().command, Command::run);
    EXPECT_EQ(parsed.value().attach_url, "http://127.0.0.1:8080");
    EXPECT_TRUE(parsed.value().kiosk);
    EXPECT_FALSE(parsed.value().config_explicit);
    EXPECT_FALSE(parsed.value().data_explicit);
  }
  {
    const auto parsed = sentinel::app::parse_cli(
        {"--config", "site.json", "--data-dir", "d", "--kiosk"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_TRUE(parsed.value().config_explicit);
    EXPECT_TRUE(parsed.value().data_explicit);
    EXPECT_EQ(parsed.value().config_path, std::filesystem::path("site.json"));
    EXPECT_EQ(parsed.value().data_dir, std::filesystem::path("d"));
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--attach=https://sentinel.local:8443/"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_EQ(parsed.value().attach_url, "https://sentinel.local:8443/");
    EXPECT_FALSE(parsed.value().kiosk);
  }
  {
    const auto parsed = sentinel::app::parse_cli({"--kiosk"});
    ASSERT_TRUE(parsed.ok()) << parsed.error().describe();
    EXPECT_TRUE(parsed.value().attach_url.empty());
    EXPECT_TRUE(parsed.value().kiosk);
  }
  expect_usage_error({"--attach", "ftp://host"}, "invalid value 'ftp://host' for --attach");
  expect_usage_error({"--attach", "http://"}, "invalid value 'http://' for --attach");
  expect_usage_error({"--attach", "http://host name"}, "for --attach");
  expect_usage_error({"--attach"}, "option '--attach' requires a value");
  expect_usage_error({"--kiosk=1"}, "unknown option '--kiosk'");
}

TEST(CliTest, RejectsUnknownAndPositionalArguments) {
  expect_usage_error({"--unknown"}, "unknown option '--unknown'");
  expect_usage_error({"--config", "site.json", "extra"}, "unexpected positional argument 'extra'");
  expect_usage_error({"start"}, "unexpected positional argument 'start'");
  expect_usage_error({"-x"}, "unknown option '-x'");
}

TEST(CliTest, RejectsMissingAndEmptyOptionValues) {
  expect_usage_error({"--config"}, "option '--config' requires a value");
  expect_usage_error({"--data-dir"}, "requires a value");
  expect_usage_error({"--port"}, "requires a value");
  expect_usage_error({"--validate-config"}, "requires a value");
  expect_usage_error({"--simulate-video"}, "requires a value");
  expect_usage_error({"--config", "--data-dir", "x"}, "option '--config' requires a value");
  expect_usage_error({"--config="}, "option '--config' requires a non-empty value");
  expect_usage_error({"--validate-config="}, "requires a non-empty value");
  expect_usage_error({"--port", "--version"}, "option '--port' requires a value");
}

TEST(CliTest, RejectsInvalidPorts) {
  for (const std::string value : {"0", "65536", "abc", "-1", "8080x", "999999999999999999999"}) {
    expect_usage_error({"--port", value}, "invalid value '" + value + "' for --port");
  }
  expect_usage_error({"--port="}, "option '--port' requires a non-empty value");
}

TEST(CliTest, RejectsConflictingActions) {
  expect_usage_error({"--validate-config", "a.json", "--simulate-video", "clip.mp4"},
                     "cannot be combined with another action option");
  expect_usage_error({"--diagnostics", "--validate-config", "a.json"},
                     "cannot be combined with another action option");
  expect_usage_error({"--simulate-video", "clip.mp4", "--diagnostics"},
                     "cannot be combined with another action option");
}

TEST(CliTest, UsageTextCoversLockedFlagsAndExitCodes) {
  const std::string_view usage = sentinel::app::usage_text();
  for (const std::string_view flag :
       {"--config", "--data-dir", "--port", "--validate-config", "--simulate-video",
        "--diagnostics", "--attach", "--kiosk", "--version", "--help"}) {
    EXPECT_NE(usage.find(flag), std::string_view::npos) << flag;
  }
  EXPECT_NE(usage.find("Desktop shell options (safe-sentinel-desktop):"), std::string_view::npos);
  EXPECT_NE(usage.find("Exit codes:"), std::string_view::npos);
}

TEST(CliTest, ValidateConfigAcceptsValidExample) {
  std::ostringstream out;
  EXPECT_EQ(sentinel::app::run_validate_config(example_path(), out), sentinel::app::kExitOk);
  const json report = parse_report(out.str());
  EXPECT_EQ(report.at("ok"), true);
  EXPECT_TRUE(report.at("errors").empty());
  EXPECT_TRUE(report.at("warnings").empty());
}

TEST(CliTest, ValidateConfigAcceptsDocumentWithWarnings) {
  json document = load_example();
  document["runtime"]["analysis_fps"] = 3;
  document["runtime"]["evidence_fps"] = 2;
  document["cameras"][0].erase("runtime_overrides");
  const TempFile file("warn.json", document.dump());

  std::ostringstream out;
  EXPECT_EQ(sentinel::app::run_validate_config(file.path(), out), sentinel::app::kExitOk);
  const json report = parse_report(out.str());
  EXPECT_EQ(report.at("ok"), true);
  EXPECT_TRUE(report.at("errors").empty());
  ASSERT_EQ(report.at("warnings").size(), 1U);
  EXPECT_EQ(report.at("warnings")[0].at("code"), "evidence_fps_below_analysis_fps");
  EXPECT_EQ(report.at("warnings")[0].at("path"), "/runtime/evidence_fps");
}

TEST(CliTest, ValidateConfigReportsSchemaErrors) {
  json document = load_example();
  document["schema_version"] = "2.0";
  const TempFile file("invalid.json", document.dump());

  std::ostringstream out;
  EXPECT_EQ(sentinel::app::run_validate_config(file.path(), out),
            sentinel::app::kExitConfigInvalid);
  const json report = parse_report(out.str());
  EXPECT_EQ(report.at("ok"), false);
  ASSERT_FALSE(report.at("errors").empty());
  EXPECT_EQ(report.at("errors")[0].at("code"), "schema");
  EXPECT_EQ(report.at("errors")[0].at("path"), "/schema_version");
}

TEST(CliTest, ValidateConfigReportsParseAndIoErrors) {
  {
    const TempFile file("broken.json", "{ \"schema_version\": ");
    std::ostringstream out;
    EXPECT_EQ(sentinel::app::run_validate_config(file.path(), out),
              sentinel::app::kExitConfigInvalid);
    const json report = parse_report(out.str());
    EXPECT_EQ(report.at("ok"), false);
    ASSERT_FALSE(report.at("errors").empty());
    EXPECT_EQ(report.at("errors")[0].at("code"), "parse_error");
    EXPECT_EQ(report.at("errors")[0].at("path"), "");
  }
  {
    const std::filesystem::path missing = std::filesystem::temp_directory_path() /
                                           "sentinel_cli_test_does_not_exist.json";
    std::error_code ignored;
    std::filesystem::remove(missing, ignored);
    std::ostringstream out;
    EXPECT_EQ(sentinel::app::run_validate_config(missing, out),
              sentinel::app::kExitConfigInvalid);
    const json report = parse_report(out.str());
    EXPECT_EQ(report.at("ok"), false);
    ASSERT_FALSE(report.at("errors").empty());
    EXPECT_EQ(report.at("errors")[0].at("code"), "io_error");
    EXPECT_NE(report.at("errors")[0].at("message").get<std::string>().find("does_not_exist.json"),
              std::string::npos);
  }
}
