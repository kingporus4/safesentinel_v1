#include <charconv>
#include <chrono>
#include <cstddef>
#include <exception>
#include <iostream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/cli.hpp"
#include "app/process_signals.hpp"
#include "app/runtime.hpp"
#include "core/env.hpp"
#include "core/version.hpp"

int main(int argc, char** argv) {
  try {
    std::vector<std::string> args;
    if (argc > 1) {
      args.reserve(static_cast<std::size_t>(argc - 1));
    }
    for (int i = 1; i < argc; ++i) {
      args.emplace_back(argv[i]);
    }

    const auto parsed = sentinel::app::parse_cli(args);
    if (!parsed) {
      std::cerr << "safe-sentinel: " << parsed.error().message << '\n'
                << "Run 'safe-sentinel --help' for usage.\n";
      return sentinel::app::kExitUsage;
    }

    const sentinel::app::CliOptions& options = parsed.value();
    if (options.command != sentinel::app::Command::show_help &&
        options.command != sentinel::app::Command::show_version &&
        (!options.attach_url.empty() || options.kiosk)) {
      std::cerr << "safe-sentinel: --attach and --kiosk are desktop shell options; "
                   "run 'safe-sentinel-desktop' instead.\n";
      return sentinel::app::kExitUsage;
    }
    switch (options.command) {
      case sentinel::app::Command::show_help:
        std::cout << sentinel::app::usage_text();
        return sentinel::app::kExitOk;
      case sentinel::app::Command::show_version:
        std::cout << sentinel::core::version::banner() << '\n';
        return sentinel::app::kExitOk;
      case sentinel::app::Command::validate_config:
        return sentinel::app::run_validate_config(options.config_to_validate, std::cout);
      case sentinel::app::Command::simulate_video:
        return sentinel::app::run_simulate_video(options.video_path, std::cout, 3.0, 5.0,
                                                 options.config_path, options.data_dir);
      case sentinel::app::Command::run: {
        sentinel::app::install_stop_handlers();
        sentinel::app::RuntimeOptions runtime_options;
        runtime_options.config_path = options.config_path;
        runtime_options.data_dir = options.data_dir;
        runtime_options.console_logging = true;
        runtime_options.http_enabled = true;
        runtime_options.bind_address = options.bind_address;
        runtime_options.http_port = options.port;
        if (const auto env_bind = sentinel::core::read_env("SAFE_SENTINEL_BIND_ADDR");
            env_bind && !env_bind->empty()) {
          runtime_options.bind_address = *env_bind;
        }
        if (const auto env_port = sentinel::core::read_env("SAFE_SENTINEL_PORT");
            env_port && !env_port->empty()) {
          unsigned int parsed_port = 0;
          const char* begin = env_port->c_str();
          const char* end = begin + env_port->size();
          const auto [ptr, ec] = std::from_chars(begin, end, parsed_port);
          if (ec == std::errc{} && ptr == end && parsed_port >= 1 && parsed_port <= 65535) {
            runtime_options.http_port = static_cast<int>(parsed_port);
          }
        }
        sentinel::app::Runtime runtime(std::move(runtime_options));
        std::string error;
        int exit_code = sentinel::app::kExitOk;
        if (!runtime.start(error, exit_code)) {
          std::cerr << "safe-sentinel: " << error << '\n';
          return exit_code;
        }
        while (!sentinel::app::stop_requested()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        runtime.stop();
        return sentinel::app::kExitOk;
      }
      case sentinel::app::Command::diagnostics:
        std::cerr << sentinel::core::version::banner() << '\n'
                  << "safe-sentinel: this build does not include the diagnostics bundle yet; "
                     "available commands are run, --simulate-video, --validate-config, --version "
                     "and --help.\n";
        return sentinel::app::kExitUnavailable;
    }
  } catch (const std::exception& error) {
    std::cerr << "safe-sentinel: fatal error: " << error.what() << '\n';
    return 70;
  }
}
