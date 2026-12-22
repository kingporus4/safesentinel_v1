#pragma once

#include <windows.h>

#include "app/cli.hpp"

namespace sentinel::desktop {

// Runs the Safe Sentinel desktop shell (Win32 + WebView2) until the user
// quits. In embedded mode it starts the Safe Sentinel runtime on a loopback
// ephemeral port; with --attach it points at an existing server. Returns the
// process exit code.
int run_desktop_shell(HINSTANCE instance, const sentinel::app::CliOptions& options);

}  // namespace sentinel::desktop
