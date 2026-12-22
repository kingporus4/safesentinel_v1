#pragma once

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

#include "core/result.hpp"

namespace sentinel::app {

// Process exit codes for the safe-sentinel executable.
inline constexpr int kExitOk = 0;
inline constexpr int kExitConfigInvalid = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitUnavailable = 3;
inline constexpr int kExitStartupFailed = 4;

enum class Command {
  run,
  validate_config,
  simulate_video,
  diagnostics,
  show_version,
  show_help,
};

// Parsed command line. Defaults match the foreground developer workflow; the
// installed service passes explicit --config and --data-dir paths.
struct CliOptions {
  Command command = Command::run;
  std::filesystem::path config_path = "configs/sentinel.json";
  std::filesystem::path data_dir = "data";
  // True when --config / --data-dir was passed explicitly; the desktop shell
  // uses per-user defaults otherwise.
  bool config_explicit = false;
  bool data_explicit = false;
  std::uint16_t port = 8080;
  std::string bind_address = "0.0.0.0";  // HTTP UI bind address (--bind)
  std::filesystem::path config_to_validate;  // validate_config only
  std::filesystem::path video_path;          // simulate_video only
  // Desktop shell (safe-sentinel-desktop) options. The headless engine rejects
  // them with a usage error instead of silently ignoring them.
  std::string attach_url;  // --attach: existing Safe Sentinel server URL
  bool kiosk = false;      // --kiosk: borderless fullscreen window
};

// Parses arguments excluding argv[0]. Supports "--name value" and
// "--name=value". Returns ErrorCode::invalid_argument with an actionable
// message on any usage error.
core::Result<CliOptions> parse_cli(const std::vector<std::string>& args);

// Help text for --help. Lists the locked Section 6.1 flags and exit codes.
std::string_view usage_text() noexcept;

// Executes --validate-config: writes the JSON validation report
// ({ok, errors, warnings}) to `out` and returns kExitOk when the document is
// valid or kExitConfigInvalid when it is unreadable, unparsable or invalid.
int run_validate_config(const std::filesystem::path& path, std::ostream& out);

// Executes --simulate-video: decodes the recorded file through the isolated
// media child, samples it at the target rates with FrameSampler and prints a
// JSON summary to `out`. When `config_path` exists, the Phase 2 vision
// pipeline (model, motion gate, tracker, privacy masks, zones) runs on the
// sampled analysis frames; otherwise the summary covers decoding + sampling
// only. Returns kExitOk, kExitConfigInvalid or kExitStartupFailed.
int run_simulate_video(const std::filesystem::path& video_path, std::ostream& out,
                       double analysis_fps = 3.0, double evidence_fps = 5.0,
                       const std::filesystem::path& config_path = {},
                       const std::filesystem::path& data_dir = {});

}  // namespace sentinel::app
