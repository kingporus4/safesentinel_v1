#include <exception>
#include <iostream>
#include <string>
#include <vector>

#include "app/cli.hpp"
#include "core/version.hpp"
#include "desktop/desktop_shell_linux.hpp"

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
      std::cerr << "safe-sentinel-desktop: " << parsed.error().message << '\n'
                << "Run 'safe-sentinel-desktop --help' for usage.\n";
      return sentinel::app::kExitUsage;
    }

    const sentinel::app::CliOptions& options = parsed.value();
    switch (options.command) {
      case sentinel::app::Command::show_help:
        std::cout << sentinel::app::usage_text();
        return sentinel::app::kExitOk;
      case sentinel::app::Command::show_version:
        std::cout << sentinel::core::version::banner() << '\n';
        return sentinel::app::kExitOk;
      case sentinel::app::Command::validate_config:
      case sentinel::app::Command::simulate_video:
      case sentinel::app::Command::diagnostics:
        std::cerr << "safe-sentinel-desktop: config validation, video simulation and diagnostics "
                     "are command-line tools in safe-sentinel. Run 'safe-sentinel-desktop --help' "
                     "to see the desktop options.\n";
        return sentinel::app::kExitUnavailable;
      case sentinel::app::Command::run:
        break;
    }

    return sentinel::desktop::run_desktop_shell(options);
  } catch (const std::exception& error) {
    std::cerr << "safe-sentinel-desktop: fatal error: " << error.what() << '\n';
    return 70;
  }
}
