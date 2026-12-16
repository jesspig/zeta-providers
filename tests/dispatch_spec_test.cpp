#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "fake_transport.hpp"
#include "test_util.hpp"
#include "zeta/providers/dispatch.hpp"
#include "zeta/runtime/json.hpp"

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace zeta::providers;
using zeta::runtime::Value;

std::optional<std::string> get_env(const char* name) {
  const char* value = std::getenv(name);
  if (value == nullptr) return std::nullopt;
  return std::string(value);
}

void set_env(const char* name, const std::optional<std::string>& value) {
#ifdef _WIN32
  _putenv_s(name, value.has_value() ? value->c_str() : "");
#else
  if (value.has_value()) {
    setenv(name, value->c_str(), 1);
  } else {
    unsetenv(name);
  }
#endif
}

struct EnvGuard {
  std::string name;
  std::optional<std::string> saved;
  explicit EnvGuard(std::string n)
      : name(std::move(n)), saved(get_env(name.c_str())) {
    set_env(name.c_str(), std::nullopt);
  }
  ~EnvGuard() { set_env(name.c_str(), saved); }
};

std::vector<AgentStreamChunk> collect(const AgentStreamFn& fn,
                                      const AgentStreamRequest& request) {
  std::vector<AgentStreamChunk> chunks;
  fn(request, [&chunks](const AgentStreamChunk& chunk) {
    chunks.push_back(chunk);
    return true;
  });
  return chunks;
}

std::optional<std::string> captured_header(const FetchRequest& request,
                                            const std::string& name) {
  for (const auto& header : request.headers) {
    if (header.first == name) return header.second;
  }
  return std::nullopt;
}

Value captured_body(const FetchRequest& request) {
  if (!request.body.has_value()) return Value::null();
  const auto parsed = zeta::runtime::parse_json(*request.body);
  if (!parsed.ok()) return Value::null();
  return std::move(*parsed.value);
}

}  // namespace

int main() {
  // dispatch.provider.spec: unknown provider, provider/model ownership.
  {
    auto fake = std::make_shared<zp_test::FakeTransport>();
    ProviderConfig config;
    config.provider = "nope";
    config.model = "x";
    config.apiKey = SecretString("dummy");
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("UNKNOWN_PROVIDER") != std::string::npos);
  }
  {
    auto fake = std::make_shared<zp_test::FakeTransport>();
    ProviderConfig config;
    config.provider = "groq";
    config.model = "sonnet";
    config.apiKey = SecretString("k");
    const auto rejected = create_provider_stream_fn(config, fake);
    CHECK(!rejected.ok());
    CHECK(rejected.error().message.find("UNKNOWN_MODEL") != std::string::npos);
    config.model = "llama";
    const auto accepted = create_provider_stream_fn(config, fake);
    CHECK(accepted.ok());
  }

  // providers.spec: missing credential names the provider env key.
  {
    EnvGuard groq_key("GROQ_API_KEY");
    EnvGuard zeta_key("ZETA_API_KEY");
    auto fake = std::make_shared<zp_test::FakeTransport>();
    ProviderConfig config;
    config.provider = "groq";
    config.model = "llama";
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("GROQ_API_KEY") != std::string::npos);
    CHECK(result.error().message.find("ZETA_API_KEY") != std::string::npos);
    CHECK_EQ_INT(fake->calls, 0);
  }

  // providers.spec: default base URL, canonical model name and headers.
  {
    EnvGuard base_env("ZETA_BASE_URL");
    auto fake = std::make_shared<zp_test::FakeTransport>();
    fake->body = "data: [DONE]\n\n";
    ProviderConfig config;
    config.provider = "groq";
    config.model = "llama";
    config.apiKey = SecretString("dummy");
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(result.ok());
    if (result.ok()) {
      const auto chunks = collect(result.value(), AgentStreamRequest{});
      CHECK(!chunks.empty());
      CHECK_STREQ(fake->captured.url,
                  "https://api.groq.com/openai/v1/chat/completions");
      CHECK_STREQ(captured_header(fake->captured, "Authorization")
                      .value_or(""),
                  "Bearer dummy");
    }
  }

  // Explicit base URL wins over the environment; canonical model names
  // replace user references in the adapter config.
  {
    EnvGuard base_env("ZETA_BASE_URL");
    set_env("ZETA_BASE_URL", std::string("https://env.test/v1"));
    auto fake = std::make_shared<zp_test::FakeTransport>();
    fake->body = "data: {\"type\":\"message_stop\"}\n\n";
    ProviderConfig config;
    config.provider = "anthropic";
    config.model = "sonnet";
    config.apiKey = SecretString("k");
    config.baseUrl = std::string("https://explicit.test/v1///");
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(result.ok());
    if (result.ok()) {
      (void)collect(result.value(), AgentStreamRequest{});
      CHECK_STREQ(fake->captured.url, "https://explicit.test/v1/messages");
      const Value body = captured_body(fake->captured);
      const Value* model = body.find("model");
      CHECK(model != nullptr && model->as_string() != nullptr &&
            *model->as_string() == "claude-sonnet-4-5");
    }
  }

  // Retry is only wrapped when the config provides it.
  {
    auto fake = std::make_shared<zp_test::FakeTransport>();
    fake->on_call = [](int call, zp_test::FakeTransport& transport) {
      if (call == 1) {
        transport.status = 500;
        transport.body = "boom";
      } else {
        transport.status = 200;
        transport.body = "data: [DONE]\n\n";
      }
    };
    ProviderConfig config;
    config.provider = "openai";
    config.model = "gpt-4o";
    config.apiKey = SecretString("k");
    config.baseUrl = std::string("https://retry.test/v1");
    const auto plain = create_provider_stream_fn(config, fake);
    CHECK(plain.ok());
    if (plain.ok()) {
      const auto chunks = collect(plain.value(), AgentStreamRequest{});
      CHECK(!chunks.empty() &&
            chunks.back().kind == AgentStreamChunk::Kind::kError);
      CHECK_EQ_INT(fake->calls, 1);
    }
    fake->calls = 0;
    ProviderRetryOptions retry;
    retry.maxRetries = 1;
    retry.initialDelayMs = 0;
    config.retry = retry;
    const auto wrapped = create_provider_stream_fn(config, fake);
    CHECK(wrapped.ok());
    if (wrapped.ok()) {
      const auto chunks = collect(wrapped.value(), AgentStreamRequest{});
      CHECK(!chunks.empty() &&
            chunks.back().kind == AgentStreamChunk::Kind::kDone);
      CHECK_EQ_INT(fake->calls, 2);
    }
  }

  // Injected credential hook supplies the key.
  {
    auto fake = std::make_shared<zp_test::FakeTransport>();
    fake->body = "data: [DONE]\n\n";
    ProviderConfig config;
    config.provider = "openai";
    config.model = "gpt-4o";
    config.baseUrl = std::string("https://hook.test/v1");
    config.credential = [](const CredentialRequest& request)
        -> std::optional<SecretString> {
      if (request.provider != "openai") return std::nullopt;
      return SecretString("hook-key");
    };
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(result.ok());
    if (result.ok()) {
      (void)collect(result.value(), AgentStreamRequest{});
      CHECK_STREQ(captured_header(fake->captured, "Authorization")
                      .value_or(""),
                  "Bearer hook-key");
    }
  }

  // Injected egress judge gates the transport before any request.
  {
    auto fake = std::make_shared<zp_test::FakeTransport>();
    ProviderConfig config;
    config.provider = "openai";
    config.model = "gpt-4o";
    config.apiKey = SecretString("k");
    config.baseUrl = std::string("https://deny.test/v1");
    config.egress = [](const EgressRequest&) { return HookDecision::kDeny; };
    const auto result = create_provider_stream_fn(config, fake);
    CHECK(result.ok());
    if (result.ok()) {
      bool threw = false;
      try {
        (void)collect(result.value(), AgentStreamRequest{});
      } catch (const ProviderStreamException& ex) {
        threw = true;
        CHECK_STREQ(ex.error.code, "EGRESS_DENIED");
      }
      CHECK(threw);
      CHECK_EQ_INT(fake->calls, 0);
    }
  }

  return zp_test::finish("dispatch_spec");
}
