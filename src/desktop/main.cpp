#include <windows.h>
#include <shellapi.h>

#include <exception>
#include <string>
#include <vector>

#include "app/cli.hpp"
#include "core/version.hpp"
#include "desktop/desktop_shell.hpp"
#include "desktop/desktop_util.hpp"

namespace {

using sentinel::desktop::narrow;
using sentinel::desktop::truncate_for_display;
using sentinel::desktop::widen;

void show_message(const std::wstring& text, UINT icon) {
  MessageBoxW(nullptr, text.c_str(), L"Safe Sentinel", MB_OK | icon);
}

std::vector<std::string> command_line_arguments() {
  std::vector<std::string> args;
  int count = 0;
  LPWSTR* raw = CommandLineToArgvW(GetCommandLineW(), &count);
  if (raw == nullptr) {
    return args;
  }
  for (int i = 1; i < count; ++i) {
    args.push_back(narrow(raw[i]));
  }
  LocalFree(raw);
  return args;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
  const auto parsed = sentinel::app::parse_cli(command_line_arguments());
  if (!parsed) {
    show_message(L"Safe Sentinel could not start:\n\n" +
                     truncate_for_display(widen(parsed.error().message), 1500) +
                     L"\n\nRun 'safe-sentinel-desktop --help' for usage.",
                 MB_ICONERROR);
    return sentinel::app::kExitUsage;
  }

  const sentinel::app::CliOptions& options = parsed.value();
  switch (options.command) {
    case sentinel::app::Command::show_help:
      show_message(widen(sentinel::app::usage_text()), MB_ICONINFORMATION);
      return sentinel::app::kExitOk;
    case sentinel::app::Command::show_version:
      show_message(widen(sentinel::core::version::banner()), MB_ICONINFORMATION);
      return sentinel::app::kExitOk;
    case sentinel::app::Command::validate_config:
    case sentinel::app::Command::simulate_video:
    case sentinel::app::Command::diagnostics:
      show_message(L"Config validation, video simulation and diagnostics are command-line tools "
                   L"in safe-sentinel.exe. Run 'safe-sentinel-desktop --help' to see the desktop "
                   L"options.",
                   MB_ICONINFORMATION);
      return sentinel::app::kExitUnavailable;
    case sentinel::app::Command::run:
      break;
  }

  try {
    return sentinel::desktop::run_desktop_shell(instance, options);
  } catch (const std::exception& error) {
    show_message(L"Safe Sentinel encountered a fatal error:\n\n" +
                     truncate_for_display(widen(error.what()), 1500),
                 MB_ICONERROR);
    return 70;
  }
}
