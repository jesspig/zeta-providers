#pragma once

// Provider dispatch (TS dispatch.ts): catalog provider lookup,
// per-provider model registry resolution, base URL resolution
// (explicit, then ZETA_BASE_URL env, then catalog default), and
// credential resolution (injected hook, else explicit key, else
// the TS env-key table). Creation failures are Result errors
// carrying the TS message texts.
//
// Extension disposition vs TS: the security-package vault/broker
// placeholder substitution is security-side fetch wrapping; here
// the injected CredentialHook is the boundary equivalent and is
// consulted once at creation (see README).

#include <memory>
#include <optional>
#include <string>

#include "zeta/providers/fetch.hpp"
#include "zeta/providers/protocol.hpp"
#include "zeta/providers/retry.hpp"

namespace zeta::providers {

struct ProviderConfig {
  std::string provider;
  std::string model;
  std::optional<SecretString> apiKey;
  std::optional<std::string> baseUrl;
  std::optional<CredentialHook> credential;
  std::optional<EgressJudge> egress;
  // nullopt disables retry wrapping (TS undefined/false); an
  // engaged value (even default-constructed) enables it.
  std::optional<ProviderRetryOptions> retry;
};

Result<AgentStreamFn> create_provider_stream_fn(
    const ProviderConfig& config,
    const std::shared_ptr<FetchTransport>& transport);

}  // namespace zeta::providers