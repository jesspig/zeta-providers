#pragma once

// Streaming provider client (IF-01) with injected credential and
// egress hooks (IF-02). This library stores no credentials and holds
// no quota or egress policy: hooks are supplied by the consuming
// application and mirror the shapes of the security hook interfaces
// (destination/operation/payload_bytes egress request, allow/deny
// decision, secret byte material) without linking that library.
//
// Cancellation is cooperative and dual-channel (DR-02): a
// CancellationToken is checked at every delivery checkpoint and
// also interrupts the underlying connection and any backoff sleep.
// After cancel() returns, no new event callback is started.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "zeta/providers/error.hpp"
#include "zeta/providers/protocol.hpp"

namespace zeta::runtime {
class Logger;
}

namespace zeta::providers {

// Copyable cancellation handle: copies share one state. cancel() is
// idempotent and wakes any thread waiting in wait_for().
class CancellationToken {
 public:
  CancellationToken();
  ~CancellationToken();
  CancellationToken(const CancellationToken&);
  CancellationToken& operator=(const CancellationToken&);
  CancellationToken(CancellationToken&&) noexcept;
  CancellationToken& operator=(CancellationToken&&) noexcept;

  void cancel() noexcept;
  [[nodiscard]] bool cancelled() const noexcept;

  // Waits up to `duration`; returns true when the full duration
  // elapsed, false when cancellation interrupted the wait.
  bool wait_for(std::chrono::milliseconds duration) const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

// Move-only secret byte material. Bytes are overwritten before
// release; copies are deleted so the material has one owner.
class SecretString {
 public:
  SecretString() = default;
  explicit SecretString(std::string value);
  SecretString(const SecretString&) = delete;
  SecretString& operator=(const SecretString&) = delete;
  SecretString(SecretString&& other) noexcept;
  SecretString& operator=(SecretString&& other) noexcept;
  ~SecretString();

  [[nodiscard]] std::string_view view() const noexcept { return data_; }
  [[nodiscard]] bool empty() const noexcept { return data_.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
  explicit operator bool() const noexcept { return !data_.empty(); }
  void wipe() noexcept;

 private:
  std::string data_;
};

struct CredentialRequest {
  std::string provider;
  std::string model;
};

// Returns credential material for one logical request, or nullopt to
// fail closed (no request is sent). Material is used only to build
// the Authorization header and is wiped when the call returns.
using CredentialHook =
    std::function<std::optional<SecretString>(const CredentialRequest&)>;

struct EgressRequest {
  std::string destination;
  std::string operation;
  std::uint64_t payload_bytes = 0;
};

enum class HookDecision : int { kAllow = 0, kDeny };

using EgressJudge = std::function<HookDecision(const EgressRequest&)>;

struct ProviderHooks {
  CredentialHook credential;
  EgressJudge egress;
};

// Retry and backoff parameters. max_attempts counts the initial
// attempt. The policy is fail-closed by validation: invalid values
// are rejected before any network activity.
struct RetryPolicy {
  int max_attempts = 3;
  std::uint64_t base_delay_ms = 100;
  std::uint64_t max_delay_ms = 5000;
  double multiplier = 2.0;
  // Server Retry-After values are honored up to this cap.
  std::uint64_t retry_after_cap_ms = 30000;
  // Jitter fraction in [0, 1]; 0 disables jitter (deterministic).
  double jitter_ratio = 0.0;
  // Returns values in [0, 1); consulted only when jitter_ratio > 0.
  std::function<double()> jitter_unit;
};

bool retry_policy_valid(const RetryPolicy& policy) noexcept;

// Delay before the attempt following failure number `failed_attempt`
// (1-based). A present Retry-After value replaces the exponential
// schedule (capped); jitter applies to the exponential path only.
std::uint64_t compute_retry_delay_ms(const RetryPolicy& policy,
                                     int failed_attempt,
                                     std::optional<std::uint64_t> retry_after_ms);

// Sleeping between attempts. Returns false when interrupted by
// cancellation. The default sleeper waits on the token.
using Sleeper =
    std::function<bool(std::uint64_t delay_ms, const CancellationToken&)>;

struct TlsOptions {
  // Fail-closed default. Disabling verification is an explicit
  // opt-in for local endpoints only.
  bool verify_peer = true;
  // Embedded CA bundle in PEM text. Empty falls back to the
  // library-embedded bundle, then to transport defaults.
  std::string ca_pem;
};

struct ClientOptions {
  // Endpoint base; requests are POSTed to base + "/v1/chat/completions".
  std::string base_url;
  std::string provider_id = "default";
  RetryPolicy retry;
  TlsOptions tls;
  ProviderHooks hooks;
  Sleeper sleeper;  // empty installs the default token-aware sleeper
  std::uint64_t connect_timeout_ms = 10000;
  std::uint64_t transfer_timeout_ms = 0;  // 0 means no total timeout
  // When true, a missing credential hook fails closed instead of
  // sending the request without an Authorization header.
  bool require_credential = false;
  // Optional structured log sink; records carry fixed messages and
  // numeric fields only (never destinations, credentials or bodies).
  zeta::runtime::Logger* logger = nullptr;
};

// CA bundle embedded into the library binary at build time (PEM
// text), or an empty view when no bundle was embedded.
std::string_view embedded_ca_pem() noexcept;

using EventCallback = std::function<void(const StreamEvent&)>;

class ProviderClient {
 public:
  explicit ProviderClient(ClientOptions options);

  [[nodiscard]] const ClientOptions& options() const noexcept { return options_; }

  // Blocking streaming call. Events are delivered synchronously on
  // the calling thread as bytes arrive (natural backpressure).
  // Thread-safe: concurrent calls share only the idempotency-key
  // registry, which is mutex-protected.
  Result<CompletionInfo> stream_chat(const ChatRequest& request,
                                     const CancellationToken& token,
                                     const EventCallback& on_event) const;
  Result<CompletionInfo> stream_chat(const ChatRequest& request,
                                     const EventCallback& on_event) const;
  // Non-streaming convenience built on stream_chat: aggregates the
  // delivered text and discards individual events.
  Result<CompletionInfo> chat(const ChatRequest& request) const;

  // Idempotency-key registry surface: every logical request key is
  // registered once and reused verbatim on each retry/resume attempt.
  [[nodiscard]] bool has_registered_idempotency_key(
      std::string_view key) const;
  [[nodiscard]] std::size_t registered_idempotency_key_count() const;

 private:
  [[nodiscard]] std::string generate_idempotency_key() const;

  ClientOptions options_;
  mutable std::mutex registry_mutex_;
  mutable std::unordered_set<std::string> idempotency_registry_;
  mutable std::atomic<std::uint64_t> key_counter_{0};
};

}  // namespace zeta::providers