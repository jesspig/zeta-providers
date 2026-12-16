#pragma once

// Model discovery (TS model-discovery.ts, P9): GET {base}/models with a
// Bearer credential, parse data[].id, de-duplicate preserving order.
// Credentials and egress decisions stay injected/transport-side.

#include <optional>
#include <string>
#include <vector>

#include "zeta/providers/error.hpp"
#include "zeta/providers/fetch.hpp"

namespace zeta::providers {

struct ModelDiscoveryConfig {
  std::string baseUrl;
  std::optional<SecretString> apiKey;
};

// Result error codes: MODELS_CREDENTIAL_REQUIRED, MODELS_HTTP_<status>,
// MODELS_INVALID_JSON, MODELS_EMPTY.
Result<std::vector<std::string>> fetch_model_ids(
    const ModelDiscoveryConfig& config, FetchTransport& transport);

}  // namespace zeta::providers
