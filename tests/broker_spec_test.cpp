#include "test_util.hpp"
#include "zeta/providers/broker.hpp"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace zeta::providers;

AgentStreamFn stream_text(std::string text) {
  return [text = std::move(text)](const AgentStreamRequest&,
                                  const ChunkSink& sink) {
    sink(AgentStreamChunk::text_string(text));
    sink(AgentStreamChunk::done(AgentStopReason::kStop));
  };
}

AgentStreamFn stream_error(std::string code, std::string message,
                            std::optional<int> status) {
  return [code = std::move(code), message = std::move(message),
          status](const AgentStreamRequest&, const ChunkSink& sink) {
    AgentStreamError error;
    error.code = code;
    error.message = message;
    error.status = status;
    sink(AgentStreamChunk::error_chunk(std::move(error)));
  };
}

std::vector<AgentStreamChunk> collect(ProviderBroker& broker,
                                      const AgentStreamRequest& request) {
  std::vector<AgentStreamChunk> chunks;
  broker.stream(request, [&chunks](const AgentStreamChunk& chunk) {
    chunks.push_back(chunk);
    return true;
  });
  return chunks;
}

bool has_text(const std::vector<AgentStreamChunk>& chunks,
              const std::string& text) {
  for (const auto& chunk : chunks) {
    if (chunk.kind == AgentStreamChunk::Kind::kTextString &&
        chunk.text == text) {
      return true;
    }
  }
  return false;
}

AgentStreamRequest request_for(std::optional<std::string> provider,
                               std::optional<std::string> model) {
  AgentStreamRequest request;
  request.provider = std::move(provider);
  request.model = std::move(model);
  return request;
}

}  // namespace

int main() {
  // broker.spec: model provider prefix routing with fallback.
  {
    ProviderBrokerOptions options;
    options.fallback = {"b"};
    ProviderBroker broker(options);
    std::vector<std::string> calls;
    broker.register_provider("a", [&calls](const AgentStreamRequest&,
                                           const ChunkSink& sink) {
      calls.push_back("a");
      sink(AgentStreamChunk::error_chunk(
          AgentStreamError{"server", "down", 503, std::nullopt,
                           std::nullopt, std::nullopt, std::nullopt}));
    });
    broker.register_provider("b", [&calls](const AgentStreamRequest&,
                                           const ChunkSink& sink) {
      calls.push_back("b");
      sink(AgentStreamChunk::text_string("fallback"));
      sink(AgentStreamChunk::done(AgentStopReason::kStop));
    });
    const auto chunks =
        collect(broker, request_for(std::nullopt, std::string("a/model")));
    CHECK_EQ_INT(calls.size(), 2);
    if (calls.size() == 2) {
      CHECK_STREQ(calls[0], "a");
      CHECK_STREQ(calls[1], "b");
    }
    CHECK(has_text(chunks, "fallback"));
  }

  // broker.spec: explicit provider beats routes; unregistered route
  // yields a provider_not_found error terminal.
  {
    ProviderBrokerOptions options;
    options.routes = {{"a", {"a"}}, {"*", {"b"}}};
    ProviderBroker broker(options);
    broker.register_provider("a", stream_text("a"));
    broker.register_provider("b", stream_text("b"));
    const auto chunks = collect(
        broker, request_for(std::string("b"), std::string("a/model")));
    CHECK(has_text(chunks, "b"));
    CHECK(!has_text(chunks, "a"));

    ProviderBroker missing;
    const auto none =
        collect(missing, request_for(std::string("none"), std::nullopt));
    CHECK(!none.empty());
    if (!none.empty()) {
      CHECK(none.back().kind == AgentStreamChunk::Kind::kError);
      CHECK_STREQ(none.back().error.code, "provider_not_found");
    }
  }

  // broker.spec: registration snapshot is taken when the stream starts;
  // observers see route and per-provider stream events.
  {
    std::vector<std::string> observed;
    ProviderBrokerOptions options;
    options.onRoute = [&observed](const std::string& route,
                                  const AgentStreamRequest&) {
      observed.push_back("route:" + route);
    };
    options.onProviderStreamEvent =
        [&observed](const std::string& provider,
                    const AgentStreamChunk& chunk) {
          observed.push_back(
              provider + ":" +
              (chunk.kind == AgentStreamChunk::Kind::kTextString ? "text"
                                                                  : "done"));
        };
    ProviderBroker broker(options);
    ProviderBroker* broker_ptr = &broker;
    broker.register_provider("a", [broker_ptr](const AgentStreamRequest&,
                                                const ChunkSink& sink) {
      broker_ptr->register_provider("a", stream_text("new"));
      sink(AgentStreamChunk::text_string("old"));
      sink(AgentStreamChunk::done(AgentStopReason::kStop));
    });
    const auto first =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK(has_text(first, "old"));
    const auto second =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK(has_text(second, "new"));
    bool saw_route = false;
    bool saw_done = false;
    for (const auto& entry : observed) {
      if (entry == "route:a") saw_route = true;
      if (entry == "a:done") saw_done = true;
    }
    CHECK(saw_route);
    CHECK(saw_done);
  }

  // broker.spec: disposer removes only its own registration; routes are
  // replaceable wholesale.
  {
    ProviderBroker broker;
    auto dispose = broker.register_provider("a", stream_text("a"));
    dispose();
    const auto gone =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK(!gone.empty() &&
          gone.back().kind == AgentStreamChunk::Kind::kError);
    broker.register_provider("a", stream_text("a"));
    broker.register_provider("b", stream_text("b"));
    broker.set_routes({{"a", {"b"}}});
    const auto routed =
        collect(broker, request_for(std::nullopt, std::string("a/model")));
    CHECK(has_text(routed, "b"));
    CHECK(!has_text(routed, "a"));
  }

  // broker.spec: passthrough suppresses the follow-up terminal while
  // normalize (retry wrapper) reports the missing completion.
  {
    ProviderBrokerOptions options;
    options.fallback = {"b"};
    ProviderBroker broker(options);
    broker.register_provider("a", [](const AgentStreamRequest&,
                                     const ChunkSink& sink) {
      sink(AgentStreamChunk::text_string("partial"));
    }, ProviderRegistrationOptions{std::nullopt,
                                   TerminalPolicy::kPassthrough});
    broker.register_provider("b", stream_text("fallback"));
    const auto chunks =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK_EQ_INT(chunks.size(), 1);
    CHECK(!has_text(chunks, "fallback"));
  }
  {
    ProviderBrokerOptions options;
    options.fallback = {"b"};
    ProviderBroker broker(options);
    broker.register_provider("a", [](const AgentStreamRequest&,
                                     const ChunkSink& sink) {
      sink(AgentStreamChunk::text_string("partial"));
    });
    broker.register_provider("b", stream_text("fallback"));
    const auto chunks =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK(!chunks.empty() &&
          chunks.back().kind == AgentStreamChunk::Kind::kError);
    CHECK(!has_text(chunks, "fallback"));
    if (!chunks.empty()) {
      CHECK_STREQ(chunks.back().error.code, "incomplete_stream");
    }
  }

  // broker.spec: nothing emitted by any route yields provider_unavailable.
  {
    ProviderBroker broker;
    broker.register_provider("a", [](const AgentStreamRequest&,
                                     const ChunkSink&) {});
    const auto chunks =
        collect(broker, request_for(std::string("a"), std::nullopt));
    CHECK(!chunks.empty());
    if (!chunks.empty()) {
      CHECK(chunks.back().kind == AgentStreamChunk::Kind::kError);
      CHECK_STREQ(chunks.back().error.code, "provider_unavailable");
    }
  }

  return zp_test::finish("broker_spec");
}
