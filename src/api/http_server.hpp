#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "api/api_context.hpp"
#include "core/result.hpp"

namespace sentinel::api {

struct HttpServerOptions {
  std::string bind_address = "0.0.0.0";
  int port = 8080;  // 0 = ephemeral port (tests)
  std::size_t max_payload_bytes = 2U * 1024U * 1024U;
  int read_timeout_seconds = 30;
  int write_timeout_seconds = 30;
};

// Embedded HTTP server (cpp-httplib, Section 6.15): static web assets, API
// routing, security headers, request size limits, JSON error model and the
// authentication/RBAC/CSRF middleware in routes.cpp.
class ApiServer {
 public:
  ApiServer(ApiContext context, HttpServerOptions options);
  ~ApiServer();

  ApiServer(const ApiServer&) = delete;
  ApiServer& operator=(const ApiServer&) = delete;

  // Binds the listening socket and starts the background accept thread. Fails
  // with a clear message when the port is busy or the address is invalid.
  core::Status start(std::string& error);
  void stop();

  [[nodiscard]] bool running() const;
  [[nodiscard]] int bound_port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace sentinel::api
