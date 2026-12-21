#pragma once

namespace sentinel::app {

// Installs SIGINT/SIGTERM (and SIGBREAK on Windows) handlers that set the
// process-wide stop flag, and clears the flag. Foreground `run` path only:
// services and tests call request_stop() instead.
void install_stop_handlers();

[[nodiscard]] bool stop_requested();

// Thread-safe stop request (used by signal handlers, service control handlers,
// and tests).
void request_stop();
void reset_stop_request();

}  // namespace sentinel::app
