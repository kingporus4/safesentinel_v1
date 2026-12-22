#include "api/http_server.hpp"

#include <atomic>
#include <exception>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "api/routes.hpp"
#include "core/logging.hpp"
#include "core/time.hpp"

namespace sentinel::api {
namespace {

using nlohmann::json;

constexpr const char* kContentSecurityPolicy =
    "default-src 'self'; img-src 'self' data: blob:; media-src 'self' blob:; "
    "style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'; "
    "frame-ancestors 'none'; base-uri 'self'; form-action 'self'";

}  // namespace

struct ApiServer::Impl {
  Impl(ApiContext ctx, HttpServerOptions opts) : context(std::move(ctx)), options(std::move(opts)) {}

  ApiContext context;
  HttpServerOptions options;
  httplib::Server server;
  std::thread thread;
  std::atomic<bool> running{false};
  int bound_port = 0;

  void configure() {
    server.set_payload_max_length(options.max_payload_bytes);
    server.set_read_timeout(options.read_timeout_seconds, 0);
    server.set_write_timeout(options.write_timeout_seconds, 0);
    server.set_keep_alive_max_count(100);
    server.set_keep_alive_timeout(5);

    server.set_exception_handler([this](const httplib::Request& req, httplib::Response& res,
                                        std::exception_ptr exception) {
      std::string detail = "unknown error";
      try {
        if (exception) {
          std::rethrow_exception(exception);
        }
      } catch (const std::exception& error) {
        detail = error.what();
      } catch (...) {
      }
      if (context.logger != nullptr) {
        context.logger->error("api", "request handler failed",
                              {{"path", req.path}, {"detail", detail}});
      }
      res.status = 500;
      res.set_content(json{{"ok", false},
                           {"error", {{"code", "internal_error"},
                                      {"message", "internal server error"}}}}
                          .dump(),
                      "application/json; charset=utf-8");
    });

    server.set_error_handler([this](const httplib::Request& req, httplib::Response& res) {
      const bool is_api = req.path == "/api" || req.path.rfind("/api/", 0) == 0;
      if (!is_api) {
        return;
      }
      if (res.get_header_value("Content-Type").rfind("application/json", 0) == 0) {
        return;  // route already produced a JSON error body
      }
      std::string code = "http_error";
      std::string message = "request failed";
      switch (res.status) {
        case 400:
          code = "bad_request";
          message = "malformed request";
          break;
        case 401:
          code = "unauthorized";
          message = "authentication required";
          break;
        case 403:
          code = "forbidden";
          message = "forbidden";
          break;
        case 404:
          code = "not_found";
          message = "endpoint not found";
          break;
        case 405:
          code = "method_not_allowed";
          message = "method not allowed";
          break;
        case 413:
          code = "payload_too_large";
          message = "request body exceeds the configured limit";
          break;
        case 415:
          code = "unsupported_media_type";
          message = "unsupported media type";
          break;
        default:
          if (res.status >= 500) {
            code = "internal_error";
            message = "internal server error";
          }
          break;
      }
      res.set_content(
          json{{"ok", false}, {"error", {{"code", code}, {"message", message}}}}.dump(),
          "application/json; charset=utf-8");
    });

    server.set_post_routing_handler([this](const httplib::Request& req, httplib::Response& res) {
      res.set_header("X-Content-Type-Options", "nosniff");
      res.set_header("X-Frame-Options", "DENY");
      res.set_header("Referrer-Policy", "no-referrer");
      res.set_header("Content-Security-Policy", kContentSecurityPolicy);
      res.set_header("Permissions-Policy", "camera=(), microphone=(), geolocation=()");
      res.set_header("X-Permitted-Cross-Domain-Policies", "none");
      res.set_header("Cross-Origin-Opener-Policy", "same-origin");
      res.set_header("Cross-Origin-Resource-Policy", "same-origin");
      const bool is_api = req.path == "/api" || req.path.rfind("/api/", 0) == 0;
      if (is_api && res.get_header_value("Cache-Control").empty()) {
        res.set_header("Cache-Control", "no-store");
      }
      return httplib::Server::HandlerResponse::Unhandled;
    });

    server.set_logger([this](const httplib::Request& req, const httplib::Response& res) {
      if (context.logger != nullptr && context.logger->enabled(core::LogLevel::debug, "api")) {
        context.logger->debug("api", "http request",
                              {{"method", req.method},
                               {"path", req.path},
                               {"status", res.status},
                               {"remote", req.remote_addr}});
      }
    });

    register_routes(server, context);

    std::error_code ec;
    if (!context.web_root.empty() && std::filesystem::is_directory(context.web_root, ec)) {
      server.set_mount_point("/", context.web_root.string());
    }
  }
};

ApiServer::ApiServer(ApiContext context, HttpServerOptions options)
    : impl_(std::make_unique<Impl>(std::move(context), std::move(options))) {}

ApiServer::~ApiServer() { stop(); }

core::Status ApiServer::start(std::string& error) {
  Impl& s = *impl_;
  error.clear();
  if (s.running.load(std::memory_order_relaxed)) {
    return core::Status::success();
  }
  s.configure();
  int assigned = -1;
  if (s.options.port == 0) {
    assigned = s.server.bind_to_any_port(s.options.bind_address);
  } else if (s.server.bind_to_port(s.options.bind_address, s.options.port)) {
    assigned = s.options.port;
  }
  if (assigned <= 0) {
    error = "cannot bind HTTP server to " + s.options.bind_address + ":" +
            std::to_string(s.options.port) + " (port in use or address unavailable)";
    return core::Status::error(core::ErrorCode::io_error, error, "http_server");
  }
  s.bound_port = assigned;
  s.thread = std::thread([&s] { s.server.listen_after_bind(); });
  s.server.wait_until_ready();
  s.running.store(true, std::memory_order_relaxed);
  if (s.context.logger != nullptr) {
    s.context.logger->info("api", "http server listening",
                           {{"address", s.options.bind_address}, {"port", assigned}});
  }
  return core::Status::success();
}

void ApiServer::stop() {
  Impl& s = *impl_;
  if (s.server.is_running() || s.running.load(std::memory_order_relaxed)) {
    s.server.stop();
  }
  if (s.thread.joinable()) {
    s.thread.join();
  }
  s.running.store(false, std::memory_order_relaxed);
  s.bound_port = 0;
}

bool ApiServer::running() const { return impl_->running.load(std::memory_order_relaxed); }

int ApiServer::bound_port() const { return impl_->bound_port; }

}  // namespace sentinel::api
