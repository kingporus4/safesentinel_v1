#include "app/process_signals.hpp"

#include <atomic>
#include <csignal>

namespace sentinel::app {
namespace {

std::atomic<bool> g_stop_requested{false};
static_assert(std::atomic<bool>::is_always_lock_free,
              "the stop flag is set from signal handlers");

void handle_stop_signal(int) { g_stop_requested.store(true, std::memory_order_relaxed); }

}  // namespace

void install_stop_handlers() {
  g_stop_requested.store(false, std::memory_order_relaxed);
  (void)std::signal(SIGINT, handle_stop_signal);
  (void)std::signal(SIGTERM, handle_stop_signal);
#ifdef _WIN32
  (void)std::signal(SIGBREAK, handle_stop_signal);
#endif
}

bool stop_requested() { return g_stop_requested.load(std::memory_order_relaxed); }

void request_stop() { g_stop_requested.store(true, std::memory_order_relaxed); }

void reset_stop_request() { g_stop_requested.store(false, std::memory_order_relaxed); }

}  // namespace sentinel::app
