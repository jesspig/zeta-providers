#include "zeta/providers/error.hpp"

namespace zeta::providers {

const char* error_code_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::kOk: return "ok";
    case ErrorCode::kInvalidArgument: return "invalid_argument";
    case ErrorCode::kCredentialUnavailable: return "credential_unavailable";
    case ErrorCode::kEgressDenied: return "egress_denied";
    case ErrorCode::kHookFailed: return "hook_failed";
    case ErrorCode::kCancelled: return "cancelled";
    case ErrorCode::kTlsVerifyFailed: return "tls_verify_failed";
    case ErrorCode::kTransport: return "transport";
    case ErrorCode::kHttpStatus: return "http_status";
    case ErrorCode::kStreamInterrupted: return "stream_interrupted";
    case ErrorCode::kInvalidPayload: return "invalid_payload";
    case ErrorCode::kProviderError: return "provider_error";
  }
  return "unknown";
}

std::string Error::message() const {
  switch (code) {
    case ErrorCode::kOk: return "ok";
    case ErrorCode::kInvalidArgument: return "invalid argument";
    case ErrorCode::kCredentialUnavailable: return "credential unavailable";
    case ErrorCode::kEgressDenied: return "egress denied by hook";
    case ErrorCode::kHookFailed: return "hook failed";
    case ErrorCode::kCancelled: return "cancelled";
    case ErrorCode::kTlsVerifyFailed: return "tls verification failed";
    case ErrorCode::kTransport: return "transport failure";
    case ErrorCode::kHttpStatus:
      return "provider http status " + std::to_string(http_status);
    case ErrorCode::kStreamInterrupted: return "stream interrupted";
    case ErrorCode::kInvalidPayload: return "invalid provider payload";
    case ErrorCode::kProviderError: return "provider error";
  }
  return "unknown error";
}

const char* Error::spec_code() const noexcept {
  switch (code) {
    case ErrorCode::kOk:
    case ErrorCode::kInvalidArgument:
    case ErrorCode::kCancelled:
      return "";
    default:
      return "E-PROV-01";
  }
}

}  // namespace zeta::providers