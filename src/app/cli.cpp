#include "app/cli.hpp"

#include <charconv>
#include <cstddef>
#include <ostream>
#include <system_error>
#include <utility>

#include "core/config.hpp"
#include "core/result.hpp"

namespace sentinel::app {
namespace {

using core::Error;
using core::ErrorCode;

Error usage_error(std::string message) {
  return Error{ErrorCode::invalid_argument, std::move(message), "cli"};
}

std::string format_error_message(const Error& error) {
  if (error.context.empty()) {
    return error.message;
  }
  return error.message + ": " + error.context;
}

bool parse_port(std::string_view text, std::uint16_t& out) {
  if (text.empty()) {
    return false;
  }
  unsigned int value = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end || value == 0 || value > 65535U) {
    return false;
  }
  out = static_cast<std::uint16_t>(value);
  return true;
}

struct ParsedCommandFlags {
  bool validate_config = false;
  bool simulate_video = false;
  bool diagnostics = false;
};

std::size_t count_commands(const ParsedCommandFlags& flags) {
  std::size_t count = 0;
  if (flags.validate_config) {
    ++count;
  }
  if (flags.simulate_video) {
    ++count;
  }
  if (flags.diagnostics) {
    ++count;
  }
  return count;
}

}  // namespace

core::Result<CliOptions> parse_cli(const std::vector<std::string>& args) {
  CliOptions options;
  ParsedCommandFlags commands;
  bool help = false;
  bool version = false;
  bool other_option = false;
  auto first_command_flag = static_cast<const char*>(nullptr);

  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "-h" || arg == "--help") {
      help = true;
      continue;
    }
    if (arg == "--version") {
      version = true;
      continue;
    }
    if (arg == "--diagnostics") {
      if (!commands.diagnostics && first_command_flag == nullptr) {
        first_command_flag = "--diagnostics";
      }
      commands.diagnostics = true;
      other_option = true;
      continue;
    }
    if (arg == "--kiosk") {
      options.kiosk = true;
      other_option = true;
      continue;
    }
    if (arg.empty() || arg[0] != '-') {
      return usage_error("unexpected positional argument '" + arg + "'");
    }

    std::string_view name(arg);
    std::string inline_value;
    bool has_inline_value = false;
    if (const std::size_t equals = arg.find('='); equals != std::string::npos) {
      name = std::string_view(arg).substr(0, equals);
      inline_value = arg.substr(equals + 1);
      has_inline_value = true;
    }

    const bool takes_value = name == "--config" || name == "--data-dir" || name == "--port" ||
                             name == "--bind" || name == "--validate-config" ||
                             name == "--simulate-video" || name == "--attach";
    if (!takes_value) {
      return usage_error("unknown option '" + std::string(name) + "'");
    }

    std::string value;
    if (has_inline_value) {
      value = std::move(inline_value);
    } else {
      if (i + 1 >= args.size()) {
        return usage_error("option '" + std::string(name) + "' requires a value");
      }
      value = args[++i];
      if (value.size() > 1 && value[0] == '-' && value[1] == '-') {
        return usage_error("option '" + std::string(name) + "' requires a value");
      }
    }
    if (value.empty()) {
      return usage_error("option '" + std::string(name) + "' requires a non-empty value");
    }

    if (name == "--config") {
      options.config_path = value;
      options.config_explicit = true;
      other_option = true;
    } else if (name == "--data-dir") {
      options.data_dir = value;
      options.data_explicit = true;
      other_option = true;
    } else if (name == "--port") {
      if (!parse_port(value, options.port)) {
        return usage_error("invalid value '" + value + "' for --port; expected 1-65535");
      }
      other_option = true;
    } else if (name == "--bind") {
      if (value.find_first_of(" \t\r\n") != std::string::npos) {
        return usage_error("invalid value '" + value + "' for --bind; expected an address or hostname");
      }
      options.bind_address = value;
      other_option = true;
    } else if (name == "--attach") {
      const bool has_http = value.rfind("http://", 0) == 0 && value.size() > 7;
      const bool has_https = value.rfind("https://", 0) == 0 && value.size() > 8;
      if ((!has_http && !has_https) ||
          value.find_first_of(" \t\r\n") != std::string::npos) {
        return usage_error("invalid value '" + value +
                           "' for --attach; expected an http:// or https:// URL");
      }
      options.attach_url = value;
      other_option = true;
    } else if (name == "--validate-config") {
      options.config_to_validate = value;
      if (!commands.validate_config && first_command_flag == nullptr) {
        first_command_flag = "--validate-config";
      }
      commands.validate_config = true;
      other_option = true;
    } else {  // --simulate-video
      options.video_path = value;
      if (!commands.simulate_video && first_command_flag == nullptr) {
        first_command_flag = "--simulate-video";
      }
      commands.simulate_video = true;
      other_option = true;
    }
  }

  if (help) {
    options.command = Command::show_help;
    return options;
  }
  if (version) {
    if (other_option) {
      return usage_error("option '--version' cannot be combined with other options");
    }
    options.command = Command::show_version;
    return options;
  }
  if (count_commands(commands) > 1) {
    return usage_error("option '" + std::string(first_command_flag) +
                       "' cannot be combined with another action option");
  }
  if (commands.validate_config) {
    options.command = Command::validate_config;
  } else if (commands.simulate_video) {
    options.command = Command::simulate_video;
  } else if (commands.diagnostics) {
    options.command = Command::diagnostics;
  } else {
    options.command = Command::run;
  }
  return options;
}

std::string_view usage_text() noexcept {
  return "Safe Sentinel - CCTV anomaly detection node\n"
         "\n"
         "Usage: safe-sentinel [options]\n"
         "\n"
         "Options:\n"
         "  --config <path>            Site configuration file (default: configs/sentinel.json)\n"
         "  --data-dir <path>          Data directory for DB, logs and clips (default: data)\n"
         "  --port <port>              HTTP UI port, 1-65535 (default: 8080)\n"
         "  --bind <address>           HTTP UI bind address (default: 0.0.0.0; use 127.0.0.1 for local only)\n"
         "  --validate-config <path>   Validate a site configuration, print a JSON report and exit\n"
         "  --simulate-video <path>    Decode and sample a recorded video, print a JSON summary and exit\n"
         "  --diagnostics              Produce a redacted diagnostics bundle\n"
         "  --version                  Print version information and exit\n"
         "  -h, --help                 Show this help and exit\n"
         "\n"
         "Desktop shell options (safe-sentinel-desktop):\n"
         "  --attach <url>             Attach to an existing Safe Sentinel server (http:// or https://)\n"
         "  --kiosk                    Start in fullscreen kiosk mode (F11 toggles, Esc exits)\n"
         "\n"
         "Exit codes:\n"
         "  0  success (or valid configuration, including warnings)\n"
         "  1  configuration unreadable, unparsable or invalid\n"
         "  2  command-line usage error\n"
         "  3  command is not available in this build\n"
         "  4  runtime startup or video simulation failed\n";
}

int run_validate_config(const std::filesystem::path& path, std::ostream& out) {
  namespace cfg = core::config;
  cfg::ValidationReport report;
  const core::Result<std::string> text = cfg::read_config_text(path);
  if (!text) {
    report.add_error("", std::string(core::to_string(text.error().code)),
                     format_error_message(text.error()));
  } else {
    const core::Result<nlohmann::json> parsed = cfg::parse_json(text.value(), path.string());
    if (!parsed) {
      report.add_error("", std::string(core::to_string(parsed.error().code)),
                       format_error_message(parsed.error()));
    } else {
      report = cfg::validate(parsed.value());
    }
  }
  out << cfg::report_to_json(report).dump(2) << '\n';
  return report.ok() ? kExitOk : kExitConfigInvalid;
}

}  // namespace sentinel::app
