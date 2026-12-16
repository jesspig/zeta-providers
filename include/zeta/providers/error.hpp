#pragma once

// Provider stream errors (TS AgentStreamError) and their
// classification (TS classifyProviderError). Error text never
// interpolates credentials, destinations or payload bodies.

#include <exception>
#include <optional>
#include <string>
#include <utility>

namespace zeta::providers {

enum class ProviderErrorKind {
  kRateLimit,
  kServer,
  kTimeout,
  kNetwork,
  kAuth,
  kInvalidRequest,
  kAborted,
  kUnknown,
};

const char* provider_error_kind_name(ProviderErrorKind kind) noexcept;

struct AgentStreamError {
  std::string code;
  std::string message;
  std::optional<int> status;
  std::optional<double> retryAfterMs;
  std::optional<std::string> provider;
  std::optional<std::string> responseId;
  // Only the incomplete-stream error carries this (TS sets it inside
  // the error object); classification drops it like TS does.
  std::optional<double> durationMs;

  [[nodiscard]] bool ok() const noexcept { return code.empty(); }
  explicit operator bool() const noexcept { return ok(); }

  // Spec family: every provider failure maps to "E-PROV-01"; an
  // empty code (success-shaped) and aborts have no spec code.
  [[nodiscard]] const char* spec_code() const noexcept {
    return (!code.empty() && code != "aborted") ? "E-PROV-01" : "";
  }
};

using Error = AgentStreamError;

// Thrown-value carrier mirroring TS throw semantics across stream
// boundaries (fetch failures, abort signals, error-chunk rethrows
// inside retry/broker wrappers).
struct ProviderStreamException : std::exception {
  AgentStreamError error;

  explicit ProviderStreamException(AgentStreamError value)
      : error(std::move(value)) {}
  const char* what() const noexcept override { return error.message.c_str(); }
};

struct ClassifiedProviderError {
  ProviderErrorKind kind = ProviderErrorKind::kUnknown;
  bool retryable = false;
  AgentStreamError error;
};

// TS classifyProviderError over an already-flattened error record
// (status/code may live at the top level; nested-record lookup in TS
// collapses into these fields at construction sites).
ClassifiedProviderError classify_provider_error(const AgentStreamError& value);

// Classification for non-ProviderStreamException thrown values
// (message only, code "unknown"), mirroring recordOf() on a JS Error.
ClassifiedProviderError classify_provider_error_from_message(std::string message);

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