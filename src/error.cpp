#include "zeta/providers/error.hpp"

#include <cctype>

namespace zeta::providers {

namespace {

std::string lower_copy(const std::string& text) {
  std::string lowered(text);
  for (char& ch : lowered) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return lowered;
}

bool contains_ci(const std::string& lowered, const char* needle) {
  return lowered.find(needle) != std::string::npos;
}

}  // namespace

const char* provider_error_kind_name(ProviderErrorKind kind) noexcept {
  switch (kind) {
    case ProviderErrorKind::kRateLimit: return "rate_limit";
    case ProviderErrorKind::kServer: return "server";
    case ProviderErrorKind::kTimeout: return "timeout";
    case ProviderErrorKind::kNetwork: return "network";
    case ProviderErrorKind::kAuth: return "auth";
    case ProviderErrorKind::kInvalidRequest: return "invalid_request";
    case ProviderErrorKind::kAborted: return "aborted";
    case ProviderErrorKind::kUnknown: return "unknown";
  }
  return "unknown";
}

ClassifiedProviderError classify_provider_error(const AgentStreamError& value) {
  const std::optional<int> status = value.status;
  const std::string raw_code = value.code.empty() ? "unknown" : value.code;
  const std::string code = lower_copy(raw_code);
  ProviderErrorKind kind = ProviderErrorKind::kUnknown;
  if (contains_ci(code, "abort")) {
    kind = ProviderErrorKind::kAborted;
  } else if ((status.has_value() && (*status == 401 || *status == 403)) ||
             contains_ci(code, "auth")) {
    kind = ProviderErrorKind::kAuth;
  } else if (contains_ci(code, "content_policy") ||
             contains_ci(code, "contentpolicy")) {
    kind = ProviderErrorKind::kInvalidRequest;
  } else if ((status.has_value() && *status == 429) ||
             contains_ci(code, "rate_limit") || contains_ci(code, "quota")) {
    kind = ProviderErrorKind::kRateLimit;
  } else if ((status.has_value() && *status >= 500) ||
             contains_ci(code, "server") || contains_ci(code, "internal")) {
    kind = ProviderErrorKind::kServer;
  } else if ((status.has_value() && *status == 408) ||
             contains_ci(code, "timeout") || contains_ci(code, "timed_out")) {
    kind = ProviderErrorKind::kTimeout;
  } else if (contains_ci(code, "network") || contains_ci(code, "fetch") ||
             contains_ci(code, "connection")) {
    kind = ProviderErrorKind::kNetwork;
  } else if ((status.has_value() && *status >= 400 && *status < 500) ||
             contains_ci(code, "invalid")) {
    kind = ProviderErrorKind::kInvalidRequest;
  }
  bool retryable = kind == ProviderErrorKind::kRateLimit ||
                   kind == ProviderErrorKind::kServer ||
                   kind == ProviderErrorKind::kTimeout ||
                   kind == ProviderErrorKind::kNetwork;
  if (!retryable && status.has_value()) {
    switch (*status) {
      case 408: case 409: case 425: case 429: case 500:
      case 502: case 503: case 504: case 529:
        retryable = true;
        break;
      default:
        break;
    }
  }
  ClassifiedProviderError result;
  result.kind = kind;
  result.retryable = kind != ProviderErrorKind::kAborted && retryable;
  result.error.code =
      kind == ProviderErrorKind::kUnknown ? raw_code : provider_error_kind_name(kind);
  result.error.message = value.message;
  result.error.status = value.status;
  result.error.retryAfterMs = value.retryAfterMs;
  result.error.provider = value.provider;
  result.error.responseId = value.responseId;
  return result;
}

ClassifiedProviderError classify_provider_error_from_message(std::string message) {
  AgentStreamError value;
  value.code = "unknown";
  value.message = std::move(message);
  return classify_provider_error(value);
}

}  // namespace zeta::providers