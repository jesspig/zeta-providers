#include "standin_server.hpp"
#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

#include <string>
#include <vector>

namespace {

const std::string kRoleFrame = "{\"id\":\"msg-1\",\"model\":\"standin-1\",\"choices\":[{\"delta\":{\"role\":\"assistant\"},\"finish_reason\":null}]}";
const std::string kHelloFrame = "{\"choices\":[{\"delta\":{\"content\":\"Hello\"},\"finish_reason\":null}]}";
const std::string kWorldFrame = "{\"choices\":[{\"delta\":{\"content\":\" world\"},\"finish_reason\":null}]}";
const std::string kFinishFrame = "{\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}";

std::string ok_body() {
  return zp_test::sse_frame(1, kRoleFrame) +
         zp_test::sse_frame(2, kHelloFrame) +
         zp_test::sse_frame(3, kWorldFrame) +
         zp_test::sse_frame(4, kFinishFrame) + "data: [DONE]\n\n";
}

}  // namespace

int main() {
  using zeta::providers::ChatRequest;
  using zeta::providers::ClientOptions;
  using zeta::providers::EventCallback;
  using zeta::providers::EventType;
  using zeta::providers::Message;
  using zeta::providers::ProviderClient;
  using zeta::providers::Role;
  using zeta::providers::SecretString;
  using zeta::providers::StreamEvent;

  zp_test::StandinServer server(
      [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
        const std::string body = ok_body();
        const std::string response = zp_test::http_ok_sse(body);
        const std::size_t header_end = response.find("\r\n\r\n") + 4;
        const bool headers_sent =
            connection.send_all(std::string_view(response).substr(0, header_end));
        // Byte-chunked delivery exercises split-frame handling in the
        // real transport, not only in the parser unit test.
        const bool body_sent = connection.send_in_chunks(body, 3, 1);
        CHECK(headers_sent && body_sent);
      });
  CHECK(server.start());

  std::string seen_provider;
  std::string seen_model;
  std::string seen_destination;
  std::string seen_operation;
  ClientOptions options;
  options.base_url = server.base_url();
  options.provider_id = "standin";
  options.hooks.credential =
      [&seen_provider, &seen_model](const zeta::providers::CredentialRequest& request) {
        seen_provider = request.provider;
        seen_model = request.model;
        return std::optional<SecretString>(SecretString("test-token-standin"));
      };
  options.hooks.egress =
      [&seen_destination, &seen_operation](const zeta::providers::EgressRequest& request) {
        seen_destination = request.destination;
        seen_operation = request.operation;
        CHECK(request.payload_bytes > 0);
        return zeta::providers::HookDecision::kAllow;
      };
  const ProviderClient client(options);

  ChatRequest request;
  request.model = "standin-1";
  request.messages = {Message{Role::kUser, "Say hello", ""}};
  request.idempotency_key = "idem-stream-1";

  std::vector<StreamEvent> events;
  const auto result = client.stream_chat(
      request, [&events](const StreamEvent& event) { events.push_back(event); });
  CHECK(result.ok());
  if (!result.ok()) {
    std::fprintf(stderr, "stream_chat failed: %s\n",
                 result.error().message().c_str());
  }
  CHECK_EQ_INT(events.size(), 4);
  if (events.size() == 4) {
    CHECK(events[0].type == EventType::kMessageStart);
    CHECK_EQ_INT(events[0].sequence, 1);
    CHECK_STREQ(events[0].role, "assistant");
    CHECK(events[1].type == EventType::kTextDelta);
    CHECK_EQ_INT(events[1].sequence, 2);
    CHECK_STREQ(events[1].text, "Hello");
    CHECK(events[2].type == EventType::kTextDelta);
    CHECK_EQ_INT(events[2].sequence, 3);
    CHECK_STREQ(events[2].text, " world");
    CHECK(events[3].type == EventType::kFinish);
    CHECK_EQ_INT(events[3].sequence, 4);
    CHECK_STREQ(events[3].finish_reason, "stop");
  }
  if (result.ok()) {
    const auto& info = result.value();
    CHECK_STREQ(info.text, "Hello world");
    CHECK_STREQ(info.message_id, "msg-1");
    CHECK_EQ_INT(info.usage.total_tokens, 5);
    CHECK_EQ_INT(info.attempts, 1);
    CHECK_EQ_INT(info.events_delivered, 4);
    CHECK_STREQ(info.idempotency_key, "idem-stream-1");
  }
  CHECK_STREQ(seen_provider, "standin");
  CHECK_STREQ(seen_model, "standin-1");
  CHECK(seen_destination.find("/v1/chat/completions") != std::string::npos);
  CHECK_STREQ(seen_operation, "chat_completion");

  const auto requests = server.requests();
  CHECK_EQ_INT(requests.size(), 1);
  if (requests.size() == 1) {
    const auto& recorded = requests[0];
    CHECK_STREQ(recorded.method, "POST");
    CHECK_STREQ(recorded.target, "/v1/chat/completions");
    CHECK_STREQ(recorded.header("Authorization"), "Bearer test-token-standin");
    CHECK_STREQ(recorded.header("Idempotency-Key"), "idem-stream-1");
    CHECK(recorded.header("Content-Type").find("application/json") !=
          std::string::npos);
    CHECK(recorded.body.find("\"model\":\"standin-1\"") != std::string::npos);
    CHECK(recorded.body.find("Say hello") != std::string::npos);
    CHECK(recorded.body.find("\"stream\":true") != std::string::npos);
  }
  CHECK(client.has_registered_idempotency_key("idem-stream-1"));
  CHECK_EQ_INT(client.registered_idempotency_key_count(), 1);

  // A logical request without a caller key gets a fresh generated key.
  ChatRequest second = request;
  second.idempotency_key.clear();
  const EventCallback counting = [](const StreamEvent&) {};
  const auto second_result = client.stream_chat(second, counting);
  CHECK(second_result.ok());
  if (second_result.ok()) {
    CHECK(!second_result.value().idempotency_key.empty());
    CHECK(second_result.value().idempotency_key != "idem-stream-1");
  }
  CHECK_EQ_INT(client.registered_idempotency_key_count(), 2);

  // Non-streaming convenience aggregates the same events.
  const auto chat_result = client.chat(request);
  CHECK(chat_result.ok());
  if (chat_result.ok()) {
    CHECK_STREQ(chat_result.value().text, "Hello world");
    CHECK_EQ_INT(chat_result.value().events_delivered, 4);
  }
  CHECK_EQ_INT(server.requests().size(), 3);

  return zp_test::finish("streaming");
}