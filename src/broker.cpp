#include "zeta/providers/broker.hpp"

#include <algorithm>
#include <stdexcept>

namespace zeta::providers {

namespace {

std::vector<std::string> unique_in_order(const std::vector<std::string>& ids) {
  std::vector<std::string> out;
  for (const auto& id : ids) {
    if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
  }
  return out;
}

std::string join_comma(const std::vector<std::string>& ids) {
  std::string joined;
  bool first = true;
  for (const auto& id : ids) {
    if (!first) joined += ", ";
    first = false;
    joined += id;
  }
  return joined;
}

}  // namespace

ProviderBroker::ProviderBroker(ProviderBrokerOptions options)
    : options_(std::move(options)),
      routes_(options_.routes),
      fallback_(options_.fallback) {}

ProviderBroker::Disposer ProviderBroker::register_provider(
    std::string id, AgentStreamFn stream_fn, ProviderRegistrationOptions options) {
  if (id.empty()) {
    throw std::invalid_argument("provider.register: id required");
  }
  if (!stream_fn) {
    throw std::invalid_argument("provider.register: streamFn required");
  }
  auto registration = std::make_shared<Registration>();
  registration->id = id;
  registration->stream_fn = std::move(stream_fn);
  registration->models = std::move(options.models);
  registration->terminal_policy = options.terminalPolicy;
  registrations_[id] = registration;
  return [this, id, registration]() mutable {
    const auto it = registrations_.find(id);
    if (it != registrations_.end() && it->second == registration) {
      registrations_.erase(it);
    }
  };
}

void ProviderBroker::unregister(const std::string& id) {
  registrations_.erase(id);
}

void ProviderBroker::set_routes(
    std::map<std::string, std::vector<std::string>> routes) {
  routes_ = std::move(routes);
}

void ProviderBroker::set_fallback(std::vector<std::string> provider_ids) {
  fallback_ = std::move(provider_ids);
}

std::vector<std::string> ProviderBroker::resolve(
    const AgentStreamRequest& request) const {
  if (request.provider.has_value()) {
    std::vector<std::string> ids = {*request.provider};
    ids.insert(ids.end(), fallback_.begin(), fallback_.end());
    return unique_in_order(ids);
  }
  std::optional<std::string> prefix;
  if (request.model.has_value()) {
    const std::size_t split = request.model->find_first_of("/:");
    prefix = split == std::string::npos ? *request.model
                                        : request.model->substr(0, split);
  }
  std::vector<std::string> explicit_ids;
  const auto append_route = [&explicit_ids](const std::string& key,
                                            const std::map<std::string, std::vector<std::string>>& routes) {
    const auto it = routes.find(key);
    if (it != routes.end()) {
      explicit_ids.insert(explicit_ids.end(), it->second.begin(), it->second.end());
    }
  };
  if (request.model.has_value()) append_route(*request.model, routes_);
  if (prefix.has_value()) append_route(*prefix, routes_);
  append_route("*", routes_);
  explicit_ids = unique_in_order(explicit_ids);
  std::vector<std::string> out;
  if (!explicit_ids.empty()) {
    out = explicit_ids;
  } else if (prefix.has_value()) {
    out = {*prefix};
  }
  out.insert(out.end(), fallback_.begin(), fallback_.end());
  return unique_in_order(out);
}

void ProviderBroker::stream(const AgentStreamRequest& request,
                            const ChunkSink& sink) {
  const std::vector<std::string> route = resolve(request);
  std::vector<std::shared_ptr<const Registration>> snapshot;
  for (const auto& id : route) {
    const auto it = registrations_.find(id);
    snapshot.push_back(it == registrations_.end() ? nullptr : it->second);
  }
  const bool all_missing = std::all_of(
      snapshot.begin(), snapshot.end(),
      [](const std::shared_ptr<const Registration>& entry) { return entry == nullptr; });
  if (all_missing) {
    if (options_.onRoute) {
      options_.onRoute(route.empty() ? std::string{} : route[0], request);
    }
    AgentStreamError error;
    error.code = "provider_not_found";
    const std::string joined = join_comma(route);
    error.message = "PROVIDER_NOT_FOUND: " + (joined.empty() ? std::string("unrouted") : joined);
    (void)sink(AgentStreamChunk::error_chunk(std::move(error)));
    return;
  }

  ProviderRetryOptions zero_retry;
  zero_retry.maxRetries = 0;
  bool emitted = false;
  for (const auto& registration : snapshot) {
    if (registration == nullptr) continue;
    const std::string& provider = registration->id;
    if (options_.onRoute) options_.onRoute(provider, request);
    if (options_.onPayload) options_.onPayload(provider, request);
    const ProviderRetryOptions retry_options =
        options_.retry.has_value() ? *options_.retry : zero_retry;
    const AgentStreamFn recovered =
        registration->terminal_policy == TerminalPolicy::kPassthrough
            ? registration->stream_fn
            : with_provider_retry(registration->stream_fn, retry_options);
    bool downstream_stop = false;
    bool broker_done = false;
    bool break_provider = false;
    try {
      recovered(request, [&](const AgentStreamChunk& chunk) -> bool {
        if (options_.onProviderStreamEvent) {
          options_.onProviderStreamEvent(provider, chunk);
        }
        if (chunk.kind == AgentStreamChunk::Kind::kDone ||
            chunk.kind == AgentStreamChunk::Kind::kError) {
          if (options_.onResponse) options_.onResponse(provider, chunk);
        }
        if (chunk.kind == AgentStreamChunk::Kind::kError) {
          if (!emitted) {
            break_provider = true;
            return false;
          }
          const bool cont = sink(chunk);
          if (!cont) downstream_stop = true;
          broker_done = true;
          return cont;
        }
        if (chunk.emitted()) emitted = true;
        const bool cont = sink(chunk);
        if (!cont) downstream_stop = true;
        if (chunk.kind == AgentStreamChunk::Kind::kDone) broker_done = true;
        return cont && !broker_done;
      });
    } catch (const ProviderStreamException& ex) {
      const AgentStreamError error = classify_provider_error(ex.error).error;
      const AgentStreamChunk chunk = AgentStreamChunk::error_chunk(error);
      if (options_.onProviderStreamEvent) {
        options_.onProviderStreamEvent(provider, chunk);
      }
      if (options_.onResponse) options_.onResponse(provider, chunk);
      if (!emitted) continue;
      (void)sink(chunk);
      return;
    } catch (const std::exception& ex) {
      const AgentStreamError error =
          classify_provider_error_from_message(ex.what()).error;
      const AgentStreamChunk chunk = AgentStreamChunk::error_chunk(error);
      if (options_.onProviderStreamEvent) {
        options_.onProviderStreamEvent(provider, chunk);
      }
      if (options_.onResponse) options_.onResponse(provider, chunk);
      if (!emitted) continue;
      (void)sink(chunk);
      return;
    }
    if (downstream_stop || broker_done) return;
    if (break_provider) continue;
    if (registration->terminal_policy == TerminalPolicy::kPassthrough && emitted) {
      return;
    }
  }
  if (!emitted) {
    AgentStreamError error;
    error.code = "provider_unavailable";
    error.message = "PROVIDER_UNAVAILABLE: " + join_comma(route);
    (void)sink(AgentStreamChunk::error_chunk(std::move(error)));
  }
}

}  // namespace zeta::providers