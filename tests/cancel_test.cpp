#include "standin_server.hpp"
#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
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

std::string headers_for(const std::string& body) {
  const std::string response = zp_test::http_ok_sse(body);
  return response.substr(0, response.find("\r\n\r\n") + 4);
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
    return value;
  }();

  // (a) Cancel inside the callback: later frames from the same chunk
  // must not be delivered (checkpoint channel).
  {
    const std::string body = ok_body();
    zp_test::StandinServer server(
        [&body](std::size_t, const zp_test::RecordedRequest&,
                zp_test::Connection& connection) {
          (void)connection.send_all(headers_for(body));
          (void)connection.send_all(zp_test::sse_frame(1, kRoleFrame));
          connection.sleep_ms(100);
          (void)connection.send_all(zp_test::sse_frame(2, kHelloFrame) +
                                    zp_test::sse_frame(3, kWorldFrame) +
                                    zp_test::sse_frame(4, kFinishFrame) +
                                    "data: [DONE]\n\n");
        });
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    const ProviderClient client(options);
    CancellationToken token;
    std::vector<StreamEvent> events;
    std::size_t delivered_at_cancel = 0;
    const auto result = client.stream_chat(
        request, token,
        [&events, &token, &delivered_at_cancel](const StreamEvent& event) {
          events.push_back(event);
          if (event.type == EventType::kTextDelta) {
            token.cancel();
            delivered_at_cancel = events.size();
          }
        });
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kCancelled);
      CHECK_EQ_INT(result.error().attempts, 1);
    }
    CHECK_EQ_INT(events.size(), 2);
    CHECK_EQ_INT(delivered_at_cancel, 2);
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  // (b) Cancel from another thread during the inter-chunk gap: the
  // connection is interrupted and no callback starts afterwards.
  {
    const std::string body = ok_body();
    zp_test::StandinServer server(
        [&body](std::size_t, const zp_test::RecordedRequest&,
                zp_test::Connection& connection) {
          (void)connection.send_all(headers_for(body));
          (void)connection.send_all(zp_test::sse_frame(1, kRoleFrame) +
                                    zp_test::sse_frame(2, kHelloFrame));
          connection.sleep_ms(600);
          (void)connection.send_all(zp_test::sse_frame(3, kWorldFrame) +
                                    zp_test::sse_frame(4, kFinishFrame) +
                                    "data: [DONE]\n\n");
        });
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    const ProviderClient client(options);
    CancellationToken token;
    std::atomic<int> delivered{0};
    std::optional<zeta::providers::Result<zeta::providers::CompletionInfo>> outcome;
    std::thread worker([&] {
      outcome = client.stream_chat(
          request, token,
          [&delivered](const StreamEvent&) { delivered.fetch_add(1); });
    });
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(5);
    while (delivered.load() < 2 &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(delivered.load() >= 2);
    const int delivered_at_cancel = delivered.load();
    token.cancel();
    worker.join();
    CHECK(outcome.has_value() && !outcome->ok());
    if (outcome && !outcome->ok()) {
      CHECK(outcome->error().code == ErrorCode::kCancelled);
      CHECK_EQ_INT(outcome->error().attempts, 1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    CHECK_EQ_INT(delivered.load(), delivered_at_cancel);
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  // (c) Cancel during backoff sleep aborts the wait promptly instead
  // of honoring the full Retry-After delay (second channel).
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_error(
              429, "slow down", {{"Retry-After", "5"}}));
        });
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    options.retry.max_attempts = 3;
    const ProviderClient client(options);
    CancellationToken token;
    std::optional<zeta::providers::Result<zeta::providers::CompletionInfo>> outcome;
    std::atomic<int> delivered{0};
    std::thread worker([&] {
      outcome = client.stream_chat(
          request, token,
          [&delivered](const StreamEvent&) { delivered.fetch_add(1); });
    });
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(5);
    while (server.requests().empty() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK_EQ_INT(server.requests().size(), 1);
    const auto cancel_moment = std::chrono::steady_clock::now();
    token.cancel();
    worker.join();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - cancel_moment);
    CHECK(elapsed < std::chrono::milliseconds(4000));
    CHECK(outcome.has_value() && !outcome->ok());
    if (outcome && !outcome->ok()) {
      CHECK(outcome->error().code == ErrorCode::kCancelled);
      CHECK_EQ_INT(outcome->error().attempts, 1);
    }
    CHECK_EQ_INT(delivered.load(), 0);
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  // (d) Pre-cancelled token: no attempt is made at all.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
        });
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.base_url();
    const ProviderClient client(options);
    CancellationToken token;
    token.cancel();
    const auto result = client.stream_chat(
        request, token, zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kCancelled);
      CHECK_EQ_INT(result.error().attempts, 0);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  return zp_test::finish("cancel");
}