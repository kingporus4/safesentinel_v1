#include "core/result.hpp"

namespace sentinel::core {

std::string_view to_string(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::ok:
      return "ok";
    case ErrorCode::invalid_argument:
      return "invalid_argument";
    case ErrorCode::not_found:
      return "not_found";
    case ErrorCode::not_implemented:
      return "not_implemented";
    case ErrorCode::io_error:
      return "io_error";
    case ErrorCode::parse_error:
      return "parse_error";
    case ErrorCode::validation_error:
      return "validation_error";
    case ErrorCode::crypto_error:
      return "crypto_error";
    case ErrorCode::db_error:
      return "db_error";
    case ErrorCode::timeout:
      return "timeout";
    case ErrorCode::cancelled:
      return "cancelled";
    case ErrorCode::resource_exhausted:
      return "resource_exhausted";
    case ErrorCode::internal_error:
      return "internal_error";
    case ErrorCode::unauthorized:
      return "unauthorized";
    case ErrorCode::forbidden:
      return "forbidden";
    case ErrorCode::conflict:
      return "conflict";
    case ErrorCode::rate_limited:
      return "rate_limited";
  }
  return "unknown";
}

std::string Error::describe() const {
  std::string out(to_string(code));
  out += ": ";
  out += message;
  if (!context.empty()) {
    out += " (";
    out += context;
    out += ")";
  }
  return out;
}

Status::Status(Error error) : error_(std::move(error)) {}

Status Status::success() { return Status(); }

Status Status::error(ErrorCode code, std::string message, std::string context) {
  return Status(Error{code, std::move(message), std::move(context)});
}

const Error& Status::error() const {
  if (!error_.has_value()) {
    throw std::logic_error("Status::error() called on an OK status");
  }
  return *error_;
}

}  // namespace sentinel::core
