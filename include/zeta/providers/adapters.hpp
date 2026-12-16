#pragma once

// Provider protocol adapters (TS adapters.ts table): openai-chat
// (also bedrock-invoke alias), openai-responses, anthropic-
// messages, google-generate. Each factory binds an adapter config
// plus a FetchTransport into an AgentStreamFn, mirroring the TS
// createXStreamFn(config, fetch) shapes and quirks.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "zeta/providers/fetch.hpp"
#include "zeta/providers/protocol.hpp"

namespace zeta::providers {

struct AdapterConfig {
  std::string baseUrl;
  SecretString apiKey;
  std::string model;
  std::string provider;
};

struct OpenAiConfig {
  std::string baseUrl;
  SecretString apiKey;
  std::string model;
  std::optional<bool> tools;
};

struct OpenAiResponsesConfig {
  std::string baseUrl;
  SecretString apiKey;
  std::string model;
};

using AdapterFactory = std::function<AgentStreamFn(
    AdapterConfig, const std::shared_ptr<FetchTransport>&)>;

// Configs are taken by value (they may hold SecretString) and
// captured via shared ownership inside the returned stream fn.
AgentStreamFn create_openai_stream_fn(
    OpenAiConfig config,
    const std::shared_ptr<FetchTransport>& transport);

AgentStreamFn create_openai_responses_stream_fn(
    OpenAiResponsesConfig config,
    const std::shared_ptr<FetchTransport>& transport);

AgentStreamFn create_anthropic_stream_fn(
    AdapterConfig config,
    const std::shared_ptr<FetchTransport>& transport);

AgentStreamFn create_google_stream_fn(
    AdapterConfig config,
    const std::shared_ptr<FetchTransport>& transport);

// Registered api ids in TS table order.
const std::vector<std::string>& provider_adapter_ids();

Result<AdapterFactory> resolve_provider_adapter(const std::string& api);

// TS toOpenAiMessages (exported for parity tests).
zeta::runtime::Value to_open_ai_messages(
    const std::vector<AgentMessage>& messages);

}  // namespace zeta::providers