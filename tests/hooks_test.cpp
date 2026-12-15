#include "standin_server.hpp"
#include "test_util.hpp"
#include "zeta/providers/providers.hpp"
#include "zeta/runtime/json.hpp"
#include "zeta/runtime/log.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

const std::string kRoleFrame = "{\"id\":\"msg-1\",\"model\":\"standin-1\",\"choices\":[{\"delta\":{\"role\":\"assistant\"},\"finish_reason\":null}]}";
const std::string kHelloFrame = "{\"choices\":[{\"delta\":{\"content\":\"Hello\"},\"finish_reason\":null}]}";
const std::string kWorldFrame = "{\"choices\":[{\"delta\":{\"content\":\" world\"},\"finish_reason\":null}]}";
const std::string kHelFrame = "{\"choices\":[{\"delta\":{\"content\":\"Hel\"},\"finish_reason\":null}]}";
const std::string kLoFrame = "{\"choices\":[{\"delta\":{\"content\":\"lo\"},\"finish_reason\":null}]}";
const std::string kFinishFrame = "{\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}";
std::string ok_body() {
  return zp_test::sse_frame(1, kRoleFrame) + zp_test::sse_frame(2, kHelloFrame) +
         zp_test::sse_frame(3, kWorldFrame) + zp_test::sse_frame(4, kFinishFrame) +
         "data: [DONE]\n\n";
}
std::string partial_body() {
  return zp_test::sse_frame(1, kRoleFrame) + zp_test::sse_frame(2, kHelFrame);
}
std::string resumed_body() {
  // Starts with a replay of sequence 2, then continues at 3.
  return zp_test::sse_frame(2, kHelFrame) + zp_test::sse_frame(3, kLoFrame) +
         zp_test::sse_frame(4, kFinishFrame) + "data: [DONE]\n\n";
}

zeta::providers::ChatRequest sample_request() {
  zeta::providers::ChatRequest request;
  request.model = "standin-1";
  request.messages = {zeta::providers::Message{
      zeta::providers::Role::kUser, "hi", ""}};
  return request;
}

zp_test::StandinServer make_server() {
  zp_test::StandinServer server(
      [](std::size_t, const zp_test::RecordedRequest&,
       zp_test::Connection& connection) {
        (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
      });
  return server;
}

}  // namespace

int main() {
  using zeta::providers::ClientOptions;
  using zeta::providers::ErrorCode;
  using zeta::providers::HookDecision;
  using zeta::providers::ProviderClient;
  using zeta::providers::SecretString;
  using zeta::providers::StreamEvent;

  // Egress denial: no request reaches the stand-in.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.hooks.egress = [](const zeta::providers::EgressRequest&) {
      return HookDecision::kDeny;
    };
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kEgressDenied);
      CHECK_EQ_INT(result.error().attempts, 0);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Throwing egress hook fails closed without leaking exception text.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.hooks.egress = [](const zeta::providers::EgressRequest&) -> HookDecision {
      throw std::runtime_error("judge boom detail");
    };
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kHookFailed);
      CHECK(result.error().message().find("boom") == std::string::npos);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Credential hook returning nothing fails closed.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.hooks.credential =
        [](const zeta::providers::CredentialRequest&)
        -> std::optional<SecretString> { return std::nullopt; };
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kCredentialUnavailable);
      CHECK_EQ_INT(result.error().attempts, 0);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Throwing credential hook fails closed.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.hooks.credential =
        [](const zeta::providers::CredentialRequest&) -> std::optional<SecretString> {
          throw std::runtime_error("store boom detail");
        };
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kHookFailed);
      CHECK(result.error().message().find("boom") == std::string::npos);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Required credential with no hook installed fails closed.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.require_credential = true;
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kCredentialUnavailable);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Throwing event callback aborts the stream as a hook failure and
  // is invoked exactly once.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    const ProviderClient client(options);
    int invocations = 0;
    const auto result = client.stream_chat(
        sample_request(),
        [&invocations](const StreamEvent&) {
          ++invocations;
          throw std::runtime_error("callback boom detail");
        });
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kHookFailed);
      CHECK_EQ_INT(result.error().attempts, 1);
      CHECK(result.error().message().find("boom") == std::string::npos);
    }
    CHECK_EQ_INT(invocations, 1);
  }

  // Validation failures happen before any network activity.
  {
    auto server = make_server();
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    const ProviderClient client(options);
    auto bad_request = sample_request();
    bad_request.model.clear();
    const auto bad_result = client.stream_chat(
        bad_request, zeta::providers::EventCallback{});
    CHECK(!bad_result.ok());
    if (!bad_result.ok()) {
      CHECK(bad_result.error().code == ErrorCode::kInvalidArgument);
      CHECK_EQ_INT(bad_result.error().attempts, 0);
    }
    ClientOptions bad_options = options;
    bad_options.retry.max_attempts = 0;
    const ProviderClient bad_client(bad_options);
    const auto policy_result = bad_client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!policy_result.ok());
    if (!policy_result.ok()) {
      CHECK(policy_result.error().code == ErrorCode::kInvalidArgument);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Log and error surfaces never carry credential material or the
  // destination (NFR-02 leak scan over the runtime log sink).
  {
    auto server = make_server();
    CHECK(server.start());
    const auto sink = std::make_shared<zeta::runtime::MemorySink>();
    zeta::runtime::Logger logger(sink, zeta::runtime::LogLevel::Trace);
    const std::string token = "super-secret-token-xyz-123";
    ClientOptions options;
    options.base_url = server.base_url();
    options.logger = &logger;
    options.hooks.credential = [token](const zeta::providers::CredentialRequest&) {
      return std::optional<SecretString>(SecretString(token));
    };
    const ProviderClient client(options);
    const auto ok_result = client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(ok_result.ok());
    ClientOptions deny_options = options;
    deny_options.hooks.egress = [](const zeta::providers::EgressRequest&) {
      return HookDecision::kDeny;
    };
    const ProviderClient deny_client(deny_options);
    const auto deny_result = deny_client.stream_chat(
        sample_request(), zeta::providers::EventCallback{});
    CHECK(!deny_result.ok());
    if (!deny_result.ok()) {
      CHECK(deny_result.error().message().find(token) == std::string::npos);
    }
    std::string haystack;
    for (const auto& record : sink->records()) {
      haystack += record.category;
      haystack += record.message;
      const auto serialized = zeta::runtime::serialize_json(record.fields);
      if (serialized.ok()) haystack += *serialized.text;
    }
    CHECK(!sink->records().empty());
    CHECK(haystack.find(token) == std::string::npos);
    CHECK(haystack.find("127.0.0.1") == std::string::npos);
    CHECK(haystack.find(server.base_url()) == std::string::npos);
  }

  return zp_test::finish("hooks");
}