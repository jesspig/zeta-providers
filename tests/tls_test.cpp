#include "standin_server.hpp"
#include "test_util.hpp"
#include "tls_fixture.hpp"
#include "zeta/providers/providers.hpp"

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
  using zeta::providers::ChatRequest;
  using zeta::providers::ClientOptions;
  using zeta::providers::ErrorCode;
  using zeta::providers::Message;
  using zeta::providers::ProviderClient;
  using zeta::providers::Role;
  using zeta::providers::StreamEvent;

  zp_test::TlsFixture fixture;
  CHECK(fixture.generate());
  CHECK(fixture.ready());
  CHECK(fixture.ca_pem().find("BEGIN CERTIFICATE") != std::string::npos);
  // The library-embedded bundle is compiled in from certs/ca-bundle.pem.
  CHECK(!zeta::providers::embedded_ca_pem().empty());
  CHECK(zeta::providers::embedded_ca_pem().find("BEGIN CERTIFICATE") !=
        std::string_view::npos);

  const ChatRequest request = [] {
    ChatRequest value;
    value.model = "standin-1";
    value.messages = {Message{Role::kUser, "hi", ""}};
    return value;
  }();

  // Positive: CA-issued server certificate verifies against the
  // embedded CA bundle supplied to the client.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
        });
    server.use_tls(fixture.server_cert(), fixture.server_key());
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.https_base_url();
    options.tls.ca_pem = fixture.ca_pem();
    const ProviderClient client(options);
    std::vector<StreamEvent> events;
    const auto result = client.stream_chat(
        request, [&events](const StreamEvent& event) { events.push_back(event); });
    CHECK(result.ok());
    if (result.ok()) CHECK_STREQ(result.value().text, "Hello world");
    CHECK_EQ_INT(events.size(), 4);
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  // Negative: a self-signed server certificate is rejected with the
  // test CA configured, in a single attempt, with no HTTP traffic.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
        });
    server.use_tls(fixture.self_signed_cert(), fixture.self_signed_key());
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.https_base_url();
    options.tls.ca_pem = fixture.ca_pem();
    const ProviderClient client(options);
    std::vector<StreamEvent> events;
    const auto result = client.stream_chat(
        request, [&events](const StreamEvent& event) { events.push_back(event); });
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kTlsVerifyFailed);
      CHECK_EQ_INT(result.error().attempts, 1);
    }
    CHECK(events.empty());
    CHECK_EQ_INT(server.requests().size(), 0);
    CHECK(server.connection_count() >= 1);
  }

  // Negative without explicit CA: fail-closed default also rejects
  // the self-signed endpoint.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
        });
    server.use_tls(fixture.self_signed_cert(), fixture.self_signed_key());
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.https_base_url();
    const ProviderClient client(options);
    const auto result = client.stream_chat(
        request, zeta::providers::EventCallback{});
    CHECK(!result.ok());
    if (!result.ok()) {
      CHECK(result.error().code == ErrorCode::kTlsVerifyFailed);
      CHECK_EQ_INT(result.error().attempts, 1);
    }
    CHECK_EQ_INT(server.requests().size(), 0);
  }

  // Explicit opt-out reaches a plaintext-equivalent local endpoint.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
         zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(ok_body()));
        });
    server.use_tls(fixture.self_signed_cert(), fixture.self_signed_key());
    CHECK(server.start());
    ClientOptions options;
    options.base_url = server.https_base_url();
    options.tls.verify_peer = false;
    const ProviderClient client(options);
    const auto result =
        client.stream_chat(request, zeta::providers::EventCallback{});
    CHECK(result.ok());
    CHECK_EQ_INT(server.requests().size(), 1);
  }

  return zp_test::finish("tls");
}