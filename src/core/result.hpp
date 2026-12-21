#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace sentinel::core {

// Stable, machine-checkable error categories (Section 17.2: production error types).
enum class ErrorCode {
  ok = 0,
  invalid_argument,
  not_found,
  not_implemented,
  io_error,
  parse_error,
  validation_error,
  crypto_error,
  db_error,
  timeout,
  cancelled,
  resource_exhausted,
  internal_error,
  unauthorized,
  forbidden,
  conflict,
  rate_limited,
};

// Canonical lower_snake_case name, e.g. "invalid_argument".
std::string_view to_string(ErrorCode code) noexcept;

struct Error {
  ErrorCode code = ErrorCode::internal_error;
  std::string message;
  // Optional operation/field context, e.g. a JSON pointer or config path.
  std::string context;

  // "code: message (context)" or "code: message".
  std::string describe() const;
};

// Result with no value (used for operations that only succeed or fail).
class Status {
 public:
  Status() = default;

  static Status success();
  static Status error(ErrorCode code, std::string message, std::string context = {});

  [[nodiscard]] bool ok() const noexcept { return !error_.has_value(); }
  explicit operator bool() const noexcept { return ok(); }

  // Precondition: !ok(). Throws std::logic_error when called on an OK status.
  const Error& error() const;

 private:
  explicit Status(Error error);

  std::optional<Error> error_;
};

// Result<T> holds either a value or an Error. Accessing the wrong alternative
// throws std::logic_error (programming error, not an expected failure path).
template <typename T>
class Result {
  static_assert(!std::is_same_v<T, Error>, "Result<Error> is not meaningful; use Status");
  static_assert(!std::is_reference_v<T>, "Result<T> stores a value; do not use reference types");

 public:
  Result(T value) : storage_(std::move(value)) {}          // NOLINT(google-explicit-constructor)
  Result(Error error) : storage_(std::move(error)) {}      // NOLINT(google-explicit-constructor)

  static Result failure(ErrorCode code, std::string message, std::string context = {}) {
    return Result(Error{code, std::move(message), std::move(context)});
  }

  [[nodiscard]] bool ok() const noexcept { return std::holds_alternative<T>(storage_); }
  explicit operator bool() const noexcept { return ok(); }

  const T& value() const& {
    ensure_ok();
    return std::get<T>(storage_);
  }
  T& value() & {
    ensure_ok();
    return std::get<T>(storage_);
  }
  T&& value() && {
    ensure_ok();
    return std::get<T>(std::move(storage_));
  }

  const T& operator*() const& { return value(); }
  T& operator*() & { return value(); }
  const T* operator->() const { return &value(); }
  T* operator->() { return &value(); }

  const Error& error() const& {
    ensure_error();
    return std::get<Error>(storage_);
  }
  Error&& error() && {
    ensure_error();
    return std::get<Error>(std::move(storage_));
  }

 private:
  void ensure_ok() const {
    if (!ok()) {
      throw std::logic_error("Result accessed without a value: " + std::get<Error>(storage_).describe());
    }
  }
  void ensure_error() const {
    if (ok()) {
      throw std::logic_error("Result::error() called on a value result");
    }
  }

  std::variant<T, Error> storage_;
};

}  // namespace sentinel::core
