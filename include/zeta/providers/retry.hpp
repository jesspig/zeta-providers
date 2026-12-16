#pragma once

// Central provider retry (TS retry.ts): classification-driven
// retry with per-kind budgets and one-shot mode. A retry happens
// only when nothing has been emitted yet; a stream that ends
// without a terminal chunk is never retried.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "zeta/providers/error.hpp"
#include "zeta/providers/protocol.hpp"

namespace zeta::providers {

inline constexpr std::uint64_t kMaxRetryDelayMs = 15ULL * 60ULL * 1000ULL;

struct ProviderRetryOptions {
  std::optional<int> maxRetries;
  std::optional<std::uint64_t> initialDelayMs;
  std::optional<std::uint64_t> maxBackoffMs;
  // TS sleep(delayMs, signal): throws ProviderStreamException
  // (aborted) when interrupted; may also return early on cancel,
  // in which case the loop head observes the token. Empty installs
  // sleep_with_abort.
  std::function<void(std::uint64_t delay_ms, const CancellationToken&)> sleep;
  // Invoked per delay computation; unset means the TS ?? 0.5 default.
  std::function<double()> random;
  // Retained for TS interface parity; delay computation in TS does
  // not consult it.
  std::function<double()> now;
  std::optional<std::uint64_t> unreachableMaxRetries;
  std::optional<std::uint64_t> timeoutMaxRetries;
  bool retryOneShot = false;
};

// TS parseRetryAfter three branches: numeric seconds (number or
// numeric string), HTTP-date string against `now_ms`, else none.
std::optional<double> parse_retry_after(std::optional<std::string> value,
                                        double now_ms);
std::optional<double> parse_retry_after_number(double seconds);

std::uint64_t retry_delay_ms(int attempt, const AgentStreamError& error,
                             const ProviderRetryOptions& options = {});

// Default sleeper: resolves after the delay, throws an aborted
// ProviderStreamException when the token is/cancels first (TS
// sleepWithAbort).
void sleep_with_abort(std::uint64_t delay_ms, const CancellationToken& token);

AgentStreamFn with_provider_retry(AgentStreamFn stream_fn,
                                  ProviderRetryOptions options = {});

}  // namespace zeta::providers