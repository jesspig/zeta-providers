#include "standin_server.hpp"
#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

#include <mutex>
#include <set>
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

}  // namespace

int main() {
  using zeta::providers::CancellationToken;
  using zeta::providers::ChatRequest;
  using zeta::providers::ClientOptions;
  using zeta::providers::ErrorCode;
  using zeta::providers::EventType;
  using zeta::providers::Message;
  using zeta::providers::ProviderClient;
  using zeta::providers::Role;
  using zeta::providers::StreamEvent;

  const ChatRequest request = [] {
    ChatRequest value;
    value.model = "standin-1";
    value.messages = {Message{Role::kUser, "hi", ""}};
    value.idempotency_key = "idem-retry-1";
    return value;
  }();

  // (a) Rate limiting: Retry-After is honored through the sleeper, the
  // same idempotency key is reused, and no event is delivered twice.
  {
    zp_test::StandinServer server(
        [](std::size_t attempt, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          if (attempt == 0) {
            (void)connection.send_all(zp_test::http_error(
                429, "slow down", {{"Retry-After", "1"}}));
          } else if (attempt == 1) {
            (void)connection.send_all(zp_test::http_error(
                429, "slow down", {{"Retry-After", "2"}}));
          } else {
            (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
          }
        });
    CHECK(server.start());
    std::vector<std::uint64_t> delays;
    ClientOptions options;
    options.base_url = server.base_url();
    options.retry.max_attempts = 3;
    options.sleeper = [&delays](std::uint64_t delay_ms,
                                const CancellationToken& token) {
      delays.push_back(delay_ms);
      return !token.cancelled();
    };
    const ProviderClient client(options);
    std::vector<StreamEvent> events;
    const auto result = client.stream_chat(
        request, [&events](const StreamEvent& event) { events.push_back(event); });
    CHECK(result.ok());
    if (result.ok()) CHECK_EQ_INT(result.value().attempts, 3);
    CHECK_EQ_INT(delays.size(), 2);
    if (delays.size() == 2) {
      CHECK_EQ_INT(delays[0], 1000);
      CHECK_EQ_INT(delays[1], 2000);
    }
    CHECK_EQ_INT(events.size(), 4);
    const auto requests = server.requests();
    CHECK_EQ_INT(requests.size(), 3);
    std::set<std::string> keys;
    for (const auto& recorded : requests) {
      keys.insert(recorded.header("Idempotency-Key"));
    }
    CHECK_EQ_INT(keys.size(), 1);
    if (!keys.empty()) CHECK_STREQ(*keys.begin(), "idem-retry-1");
  }

  // (b) Disconnect mid-stream then resume: Last-Event-ID is sent, a
  // replayed frame is de-duplicated, and order/text are preserved.
  {
    std::mutex capture_mutex;
    std::string last_event_id;
    zp_test::StandinServer server(
        [&capture_mutex, &last_event_id](
            std::size_t attempt, const zp_test::RecordedRequest& recorded,
            zp_test::Connection& connection) {
          if (attempt == 0) {
            (void)connection.send_all(zp_test::http_ok_sse(partial_body()));
          } else {
            const std::lock_guard<std::mutex> lock(capture_mutex);
            last_event_id = recorded.header("Last-Event-ID");
            (void)connection.send_all(zp_test::http_ok_sse(resumed_body()));
          }
        });
    CHECK(server.start());
    std::vector<std::uint64_t> delays;
    ClientOptions options;
    options.base_url = server.base_url();
    options.retry.max_attempts = 3;
    options.retry.base_delay_ms = 100;
    options.sleeper = [&delays](std::uint64_t delay_ms,
                                const CancellationToken& token) {
      delays.push_back(delay_ms);
      return !token.cancelled();
    };
    const ProviderClient client(options);
    std::vector<StreamEvent> events;
    const auto result = client.stream_chat(
        request, [&events](const StreamEvent& event) { events.push_back(event); });
    CHECK(result.ok());
    if (result.ok()) {
      CHECK_EQ_INT(result.value().attempts, 2);
      CHECK_STREQ(result.value().text, "Hello");
    }
    CHECK_STREQ(last_event_id, "2");
    CHECK_EQ_INT(delays.size(), 1);
    if (delays.size() == 1) CHECK_EQ_INT(delays[0], 100);
    CHECK_EQ_INT(events.size(), 4);
    if (events.size() == 4) {
      CHECK_EQ_INT(events[0].sequence, 1);
      CHECK_EQ_INT(events[1].sequence, 2);
      CHECK_STREQ(events[1].text, "Hel");
      CHECK_EQ_INT(events[2].sequence, 3);
      CHECK_STREQ(events[2].text, "lo");
      CHECK(events[3].type == EventType::kFinish);
    }
    CHECK_EQ_INT(server.requests().size(), 2);
  }

  // (c) Terminal HTTP status is not retried.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          (void)connection.send_all(
              zp_test::http_error(401, "unauthorized", {}));
        });
    CHECK(server.start());
    std::vector<std::uint64_t> delays;
    ClientOptions options;
    options.base_url = server.base_url();
    options.retry.max_attempts = 3;
    options.sleeper = [&delays](std::uint64_t delay_ms,
                                const CancellationToken& token) {
      delays.push_back(delay_ms);
      return !token.cancelled();
    };
    const ProviderClient client(options);
    const auto result = client.stream_chat(request, zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kHttpStatus);
      CHECK_EQ_INT(result.error().http_status, 401);
      CHECK_EQ_INT(result.error().attempts, 1);
    }
    CHECK(delays.empty());
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  // (d) Retryable status exhausts attempts and surfaces structured error.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_error(500, "boom", {}));
        });
    CHECK(server.start());
    std::vector<std::uint64_t> delays;
    ClientOptions options;
    options.base_url = server.base_url();
    options.retry.max_attempts = 2;
    options.retry.base_delay_ms = 100;
    options.sleeper = [&delays](std::uint64_t delay_ms,
                                const CancellationToken& token) {
      delays.push_back(delay_ms);
      return !token.cancelled();
    };
    const ProviderClient client(options);
    const auto result = client.stream_chat(request, zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kHttpStatus);
      CHECK_EQ_INT(result.error().http_status, 500);
      CHECK_EQ_INT(result.error().attempts, 2);
    }
    CHECK_EQ_INT(delays.size(), 1);
    if (delays.size() == 1) CHECK_EQ_INT(delays[0], 100);
    CHECK_EQ_INT(server.requests().size(), 2);
  }

  return zp_test::finish("retry");
}