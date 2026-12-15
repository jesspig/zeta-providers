#pragma once

// Structured errors for the provider layer (IF-01, E-PROV-01). Error
// text is fixed per error code: credentials, request payloads,
// destinations and provider response bodies are never interpolated,
// so messages are safe to log.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace zeta::providers {

enum class ErrorCode : int {
  kOk = 0,
  kInvalidArgument,
  kCredentialUnavailable,
  kEgressDenied,
  kHookFailed,
  kCancelled,
  kTlsVerifyFailed,
  kTransport,
  kHttpStatus,
  kStreamInterrupted,
  kInvalidPayload,
  kProviderError,
};

// Fixed machine-readable name per code (for example "tls_verify_failed").
const char* error_code_name(ErrorCode code) noexcept;

struct Error {
  ErrorCode code = ErrorCode::kOk;
  int http_status = 0;   // provider HTTP status when relevant, else 0
  int native_code = 0;   // transport-native code (for example a curl code)
  int attempts = 0;      // transport attempts made before this outcome

  [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::kOk; }
  explicit operator bool() const noexcept { return ok(); }

  // Fixed safe message for the code; contains no caller data. The HTTP
  // status case appends the numeric status only.
  [[nodiscard]] std::string message() const;

  // Spec family: provider-scope failures map to "E-PROV-01"; success,
  // invalid arguments and cancellation have no spec code and return an
  // empty string.
  [[nodiscard]] const char* spec_code() const noexcept;
};

inline Error make_error(ErrorCode code, int http_status = 0, int native_code = 0,
                       int attempts = 0) {
  return Error{code, http_status, native_code, attempts};
}

template <typename T>
class Result {
 public:
  Result(T value) : value_(std::move(value)) {}
  Result(Error error) : error_(std::move(error)) {}

  [[nodiscard]] bool ok() const noexcept { return value_.has_value(); }
  explicit operator bool() const noexcept { return ok(); }
  [[nodiscard]] const Error& error() const noexcept { return error_; }
  [[nodiscard]] T& value() & { return *value_; }
  [[nodiscard]] const T& value() const& { return *value_; }
  [[nodiscard]] T&& value() && { return std::move(*value_); }
  T* operator->() { return &*value_; }
  const T* operator->() const { return &*value_; }

 private:
  std::optional<T> value_;
  Error error_;
};

template <>
class Result<void> {
 public:
  Result() = default;
  Result(Error error) : error_(std::move(error)) {}
  static Result success() { return Result{}; }

  [[nodiscard]] bool ok() const noexcept { return error_.ok(); }
  explicit operator bool() const noexcept { return ok(); }
  [[nodiscard]] const Error& error() const noexcept { return error_; }

 private:
  Error error_;
};

}  // namespace zeta::providers