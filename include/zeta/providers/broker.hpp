#pragma once

// Provider broker (TS broker.ts, P7): route resolution with
// fallback, per-registration terminal policy (normalize wraps
// retry; passthrough does not), snapshot semantics, and observer
// hooks. Failure to emit anything from a provider falls through
// to the next route entry; once emitted, errors are terminal.

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "zeta/providers/protocol.hpp"
#include "zeta/providers/retry.hpp"

namespace zeta::providers {

enum class TerminalPolicy { kNormalize, kPassthrough };

struct ProviderRegistrationOptions {
  std::optional<std::vector<std::string>> models;
  TerminalPolicy terminalPolicy = TerminalPolicy::kNormalize;
};

struct ProviderBrokerOptions {
  std::map<std::string, std::vector<std::string>> routes;
  std::vector<std::string> fallback;
  std::optional<ProviderRetryOptions> retry;
  std::function<void(const std::string& route, const AgentStreamRequest&)> onRoute;
  std::function<void(const std::string& provider, const AgentStreamRequest&)> onPayload;
  std::function<void(const std::string& provider, const AgentStreamChunk&)> onResponse;
  std::function<void(const std::string& provider, const AgentStreamChunk&)> onProviderStreamEvent;
};

class ProviderBroker {
 public:
  using Disposer = std::function<void()>;

  explicit ProviderBroker(ProviderBrokerOptions options = {});

  // Throws std::invalid_argument with the TS messages on an empty
  // id or empty stream fn.
  Disposer register_provider(std::string id, AgentStreamFn stream_fn,
                             ProviderRegistrationOptions options = {});
  void unregister(const std::string& id);
  void set_routes(std::map<std::string, std::vector<std::string>> routes);
  void set_fallback(std::vector<std::string> provider_ids);
  [[nodiscard]] std::vector<std::string> resolve(
      const AgentStreamRequest& request) const;
  void stream(const AgentStreamRequest& request, const ChunkSink& sink);

 private:
  struct Registration {
    std::string id;
    AgentStreamFn stream_fn;
    std::optional<std::vector<std::string>> models;
    TerminalPolicy terminal_policy = TerminalPolicy::kNormalize;
  };

  ProviderBrokerOptions options_;
  std::map<std::string, std::vector<std::string>> routes_;
  std::vector<std::string> fallback_;
  std::map<std::string, std::shared_ptr<const Registration>> registrations_;
};

}  // namespace zeta::providers