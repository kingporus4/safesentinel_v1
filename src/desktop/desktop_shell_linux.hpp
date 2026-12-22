#pragma once

#include "app/cli.hpp"

namespace sentinel::desktop {

// Runs the Safe Sentinel desktop shell (GTK3 + WebKit2GTK 4.1) until the user
// quits. In embedded mode it starts the Safe Sentinel runtime on a loopback
// ephemeral port; with --attach it points at an existing server. Returns the
// process exit code.
int run_desktop_shell(const sentinel::app::CliOptions& options);

}  // namespace sentinel::desktop
