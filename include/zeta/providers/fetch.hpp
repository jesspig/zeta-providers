#pragma once

// Fetch transport abstraction (TS fetchImpl analogue) plus the
// curl-backed implementation. Adapters speak to FetchTransport,
// never to curl directly, so spec-parity tests can script the
// transport exactly like the TS fake-fetch captures.
//
// Egress judgement and credential resolution are injected hooks
// (IF-02): this library stores no credentials and holds no egress
// policy. The security package boundary wrappers (placeholder
// substitution, allowlist rules) live on the security side; here
// the observable contract is: judged before any socket use, and
// secret material only ever appears in the auth header value.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "zeta/providers/protocol.hpp"

namespace zeta::runtime {
class Logger;
}

namespace zeta::providers {

struct CredentialRequest {
  std::string provider;
  std::string model;
};

using CredentialHook =
    std::function<std::optional<SecretString>(const CredentialRequest&)>;

struct EgressRequest {
  std::string destination;
  std::string operation;
  std::uint64_t payload_bytes = 0;
};

enum class HookDecision : int { kAllow = 0, kDeny };

using EgressJudge = std::function<HookDecision(const EgressRequest&)>;


struct FetchRequest {
  std::string url;
  std::string method = "GET";
  std::vector<std::pair<std::string, std::string>> headers;
  std::optional<std::string> body;
  const CancellationToken* token = nullptr;
};

struct HttpResponseHead {
  int status = 0;
  std::vector<std::pair<std::string, std::string>> headers;
  bool body_present = true;

  [[nodiscard]] std::optional<std::string> header(std::string_view name) const;
};

struct FetchOutcome {
  bool aborted = false;           // token cancelled / sink stopped us
  bool transport_failed = false;  // thrown-equivalent failure below
  int native_code = 0;            // transport-native code (curl)
};

class FetchTransport {
 public:
  virtual ~FetchTransport() = default;

  // Performs one request. head_sink is invoked once response
  // headers are complete (returning false aborts before the body
  // is consumed). body_sink receives body bytes incrementally
  // (returning false aborts the transfer). Transport failures
  // throw ProviderStreamException; token cancellation surfaces
  // through FetchOutcome::aborted without throwing.
  virtual void perform(const FetchRequest& request,
                       const std::function<bool(const HttpResponseHead&)>& head_sink,
                       const std::function<bool(std::string_view)>& body_sink,
                       FetchOutcome& outcome) = 0;
};

// Decorator: consults the egress judge before touching the inner
// transport. Denial throws ProviderStreamException whose message
// carries EGRESS_DENIED (never the destination); a throwing judge
// fails closed the same way.
std::shared_ptr<FetchTransport> with_egress_judge(
    std::shared_ptr<FetchTransport> inner, EgressJudge judge);

struct TlsOptions {
  bool verify_peer = true;
  std::string ca_pem;
};

// CA bundle embedded into the library binary at build time (PEM
// text), or an empty view when no bundle was embedded.
std::string_view embedded_ca_pem() noexcept;

struct CurlTransportOptions {
  TlsOptions tls;
  std::uint64_t connect_timeout_ms = 10000;
  std::uint64_t transfer_timeout_ms = 0;  // 0 means no total timeout
  // Consulted before the first request and before each redirect
  // hop (TS outbound fetch per-hop gate).
  EgressJudge egress;
  zeta::runtime::Logger* logger = nullptr;
};

struct CollectedResponse {
  HttpResponseHead head;
  std::string body;
};

// Buffered request/response exchange for non-streaming callers
// (model discovery, image fetch). Transport failures come back as
// a Result error carrying the thrown ProviderStreamException error.
Result<CollectedResponse> perform_collect(FetchTransport& transport,
                                          const FetchRequest& request);

class CurlFetchTransport final : public FetchTransport {
 public:
  explicit CurlFetchTransport(CurlTransportOptions options = {});
  void perform(const FetchRequest& request,
               const std::function<bool(const HttpResponseHead&)>& head_sink,
               const std::function<bool(std::string_view)>& body_sink,
               FetchOutcome& outcome) override;

 private:
  friend std::shared_ptr<FetchTransport> with_egress_judge(
      std::shared_ptr<FetchTransport>, EgressJudge);
  CurlTransportOptions options_;
};

}  // namespace zeta::providers