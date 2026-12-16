#include "standin_server.hpp"
#include "test_util.hpp"
#include "tls_fixture.hpp"
#include "zeta/providers/fetch.hpp"

#include "zeta/providers/adapters.hpp"
#include "zeta/providers/retry.hpp"

#include <chrono>
#include <future>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace zeta::providers;

struct Capture {
  int status = 0;
  std::string body;
  int callbacks = 0;
  bool aborted = false;
};

// Runs one real curl-backed request against a stand-in server.
Capture run_request(const CurlTransportOptions& options, const std::string& url,
                    CancellationToken* token = nullptr,
                    const std::function<bool(std::string_view, int)>& hook = {}) {
  CurlFetchTransport transport(options);
  FetchRequest request;
  request.url = url;
  request.method = "GET";
  request.token = token;
  Capture capture;
  FetchOutcome outcome;
  transport.perform(
      request,
      [&capture](const HttpResponseHead& head) {
        capture.status = head.status;
        return true;
      },
      [&capture, &hook](std::string_view bytes) {
        ++capture.callbacks;
        capture.body.append(bytes);
        return hook ? hook(bytes, capture.callbacks) : true;
      },
      outcome);
  capture.aborted = outcome.aborted;
  return capture;
}

struct Attempt {
  bool ok = false;
  Capture capture;
  std::string error_message;
};

// Failure-isolated wrapper: a transport exception becomes a FAIL line in the
// caller instead of aborting the whole suite.
Attempt attempt(const CurlTransportOptions& options, const std::string& url,
                CancellationToken* token = nullptr,
                const std::function<bool(std::string_view, int)>& hook = {}) {
  Attempt result;
  try {
    result.capture = run_request(options, url, token, hook);
    result.ok = true;
  } catch (const ProviderStreamException& ex) {
    result.error_message = ex.error.message;
  } catch (const std::exception& ex) {
    result.error_message = ex.what();
  }
  return result;
}

CurlTransportOptions verified_options(const zp_test::TlsFixture& fixture) {
  CurlTransportOptions options;
  options.connect_timeout_ms = 5000;
  options.transfer_timeout_ms = 15000;
  options.tls.ca_pem = fixture.ca_pem();
  return options;
}

}  // namespace

int main() {
  zp_test::TlsFixture fixture;
  const bool fixture_ready = fixture.generate();
  CHECK(fixture_ready);
  if (!fixture_ready) {
    // Certificate generation depends on the platform mbedTLS build;
    // report instead of running TLS cases against an empty PKI.
    return zp_test::finish("fetch_transport_spec");
  }

  // 1. CA-signed server: streaming round trip over real HTTPS.
  {
    const std::string stream_body =
        zp_test::sse_frame(1, "{\"choices\":[{\"delta\":{\"content\":\"hi\"}}]}") +
        zp_test::sse_frame(2, "[DONE]");
    zp_test::StandinServer server(
        [stream_body](std::size_t, const zp_test::RecordedRequest&,
                      zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse(stream_body));
        });
    server.use_tls(fixture.server_cert(), fixture.server_key());
    CHECK(server.start());
    const Attempt attempted =
        attempt(verified_options(fixture), server.https_base_url() + "/v1/stream");
    CHECK(attempted.ok);
    if (attempted.ok) {
      const Capture& capture = attempted.capture;
      CHECK_EQ_INT(capture.status, 200);
      CHECK_STREQ(capture.body, stream_body);
      CHECK(capture.callbacks >= 1);
      CHECK(!capture.aborted);
    }
    const auto recorded = server.requests();
    CHECK_EQ_INT(recorded.size(), 1);
    if (!recorded.empty()) {
      CHECK_STREQ(recorded[0].method, "GET");
      CHECK_STREQ(recorded[0].target, "/v1/stream");
    }
    server.stop();
  }

  // 2. Self-signed server certificate is rejected by verification.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse("data: x\n\n"));
        });
    server.use_tls(fixture.self_signed_cert(), fixture.self_signed_key());
    CHECK(server.start());
    const Attempt rejected =
        attempt(verified_options(fixture), server.https_base_url() + "/v1/stream");
    CHECK(!rejected.ok);
    CHECK_STREQ(rejected.error_message, "fetch failed");
    CHECK_EQ_INT(server.requests().size(), 0);
    server.stop();
  }

  // 3. Explicitly disabling verification connects to the same server.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          (void)connection.send_all(zp_test::http_ok_sse("data: insecure\n\n"));
        });
    server.use_tls(fixture.self_signed_cert(), fixture.self_signed_key());
    CHECK(server.start());
    CurlTransportOptions options;
    options.connect_timeout_ms = 5000;
    options.transfer_timeout_ms = 15000;
    options.tls.verify_peer = false;
    const Attempt attempted =
        attempt(options, server.https_base_url() + "/v1/stream");
    CHECK(attempted.ok);
    if (attempted.ok) {
      CHECK_EQ_INT(attempted.capture.status, 200);
      CHECK_STREQ(attempted.capture.body, "data: insecure\n\n");
      CHECK(!attempted.capture.aborted);
    }
    server.stop();
  }

  // 4. Mid-stream cancellation: no callback after the transfer returns.
  {
    zp_test::StandinServer server(
        [](std::size_t, const zp_test::RecordedRequest&,
           zp_test::Connection& connection) {
          const std::string head =
              "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
              "Content-Length: 100000\r\nConnection: close\r\n\r\n";
          if (!connection.send_all(head)) return;
          const std::string chunk = "data: " + std::string(100, 120) + "\n\n";
          for (int i = 0; i < 50; ++i) {
            if (!connection.send_all(chunk)) break;
            connection.sleep_ms(10);
          }
        });
    server.use_tls(fixture.server_cert(), fixture.server_key());
    CHECK(server.start());
    CancellationToken token;
    const Attempt attempted = attempt(
        verified_options(fixture), server.https_base_url() + "/v1/stream", &token,
        [&token](std::string_view, int callbacks) {
          if (callbacks == 1) token.cancel();
          return true;
        });
    CHECK(attempted.ok);
    if (attempted.ok) {
      CHECK(attempted.capture.aborted);
      CHECK_EQ_INT(attempted.capture.callbacks, 1);
    }
    const int at_return = attempted.capture.callbacks;
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK_EQ_INT(attempted.capture.callbacks, at_return);
    server.stop();
  }

  // 5. Large response arrives complete across many body callbacks.
  {
    std::string big;
    big.reserve(256 * 1024);
    for (int i = 0; i < 256 * 1024; ++i) {
      big.push_back(static_cast<char>(48 + (i % 64)));
    }
    zp_test::StandinServer server(
        [big](std::size_t, const zp_test::RecordedRequest&,
              zp_test::Connection& connection) {
          const std::string head =
              "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
              "Content-Length: " + std::to_string(big.size()) +
              "\r\nConnection: close\r\n\r\n";
          if (!connection.send_all(head)) return;
          (void)connection.send_in_chunks(big, 8192, 0);
        });
    server.use_tls(fixture.server_cert(), fixture.server_key());
    CHECK(server.start());
    const Attempt attempted =
        attempt(verified_options(fixture), server.https_base_url() + "/large");
    CHECK(attempted.ok);
    if (attempted.ok) {
      CHECK_EQ_INT(attempted.capture.status, 200);
      CHECK_EQ_INT(attempted.capture.body.size(), big.size());
      CHECK(attempted.capture.body == big);
      CHECK(attempted.capture.callbacks > 1);
    }
    server.stop();
  }

  {
    zp_test::StandinServer target([](auto, const auto&, auto& conn) {
      conn.send_all(zp_test::http_ok_sse("ok"));
    });
    CHECK(target.start());
    zp_test::StandinServer origin([&](auto, const auto& req, auto& conn) {
      const auto location = req.target == "/start" ? "/next" : target.base_url() +
          "/end?%6Bey=fixture&safe=1&X-test-token=fixture&clientSecret=fixture";
      conn.send_all(zp_test::http_error(307, "", {{"Location", location}}));
    });
    CHECK(origin.start());
    FetchRequest request;
    request.url = origin.base_url() + "/start";
    request.headers = {{"Authorization", "fixture"}, {"X-Api-Key", "fixture"},
                       {"x-Goog-API-key", "fixture"}, {"Cookie", "id=fixture"},
                       {"Proxy-Authorization", "fixture"}, {"X-Zeta-Token", "fixture"},
                       {"X-Client-Credential", "fixture"}, {"Accept", "text/event-stream"}};
    CurlFetchTransport transport;
    CHECK(perform_collect(transport, request).ok());
    const auto same = origin.requests();
    const auto other = target.requests();
    CHECK_EQ_INT(same.size(), 2);
    CHECK_EQ_INT(other.size(), 1);
    if (same.size() == 2 && other.size() == 1) {
      CHECK(other[0].target == "/end?safe=1");
      for (const auto& [name, value] : request.headers) {
        CHECK(same[1].header(name) == value);
        CHECK(other[0].has_header(name) == (name == "Accept"));
      }
    }
  }

  {
    zp_test::StandinServer plain([](auto, const auto&, auto& conn) {
      conn.send_all(zp_test::http_ok_sse("unexpected"));
    });
    CHECK(plain.start());
    zp_test::StandinServer secure([&](auto, const auto&, auto& conn) {
      conn.send_all(zp_test::http_error(302, "", {{"Location", plain.base_url()}}));
    });
    secure.use_tls(fixture.server_cert(), fixture.server_key());
    CHECK(secure.start());
    const auto result = attempt(verified_options(fixture), secure.https_base_url());
    CHECK(!result.ok);
    CHECK_EQ_INT(secure.requests().size(), 1);
    CHECK_EQ_INT(plain.connection_count(), 0);
  }

  {
    zp_test::StandinServer blocked([](auto, const auto&, auto& conn) {
      conn.send_all(zp_test::http_ok_sse("unexpected"));
    });
    CHECK(blocked.start());
    const auto denied = blocked.base_url() + "/blocked";
    zp_test::StandinServer first([&](auto, const auto&, auto& conn) {
      conn.send_all(zp_test::http_error(307, "", {{"Location", denied}}));
    });
    CHECK(first.start());
    std::vector<std::string> checked;
    auto gated = with_egress_judge(std::make_shared<CurlFetchTransport>(),
        [&](const EgressRequest& req) {
          checked.push_back(req.destination);
          return req.destination == denied ? HookDecision::kDeny : HookDecision::kAllow;
        });
    FetchRequest request;
    request.url = first.base_url() + "/start";
    const auto response = perform_collect(*gated, request);
    CHECK(!response.ok());
    CHECK((checked == std::vector<std::string>{request.url, denied}));
    CHECK_EQ_INT(blocked.connection_count(), 0);
  }

  {
    zp_test::StandinServer server([](auto, const auto&, auto& conn) {
      conn.send_all("HTTP/1.1 100 Continue\r\n\r\n" + zp_test::http_ok_sse("data: x\n\n"));
    });
    CHECK(server.start());
    for (bool throw_in_head : {true, false}) {
      CurlFetchTransport transport;
      FetchRequest request;
      request.url = server.base_url();
      FetchOutcome outcome;
      struct SinkFailure {};
      int heads = 0;
      bool caught = false;
      try {
        transport.perform(request, [&](const HttpResponseHead& head) {
          ++heads;
          CHECK_EQ_INT(head.status, 200);
          if (throw_in_head) throw SinkFailure{};
          return true;
        }, [](std::string_view) -> bool { throw SinkFailure{}; }, outcome);
      } catch (const SinkFailure&) {
        caught = true;
      }
      CHECK(caught);
      CHECK_EQ_INT(heads, 1);
    }
  }

  // The server cannot send DONE until the adapter has delivered text.
  {
    std::promise<void> received;
    auto signal = received.get_future();
    bool before_done = false;
    zp_test::StandinServer server([&](auto index, const auto&, auto& conn) {
      if (index == 0) {
        conn.send_all(zp_test::http_error(429, "", {{"Retry-After", "1"}}));
        return;
      }
      const auto first = zp_test::sse_frame(1, R"({"choices":[{"delta":{"content":"hi"}}]})");
      const auto end = zp_test::sse_frame(2, "[DONE]");
      const auto response = zp_test::http_ok_sse(first + end);
      if (!conn.send_all(response.substr(0, response.size() - end.size()))) return;
      before_done = signal.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
      conn.send_all(end);
    });
    CHECK(server.start());
    ProviderRetryOptions retry;
    retry.maxRetries = 1;
    std::vector<std::uint64_t> delays;
    retry.sleep = [&](auto ms, const auto&) { delays.push_back(ms); };
    auto stream = with_provider_retry(create_openai_stream_fn(
        {server.base_url(), SecretString("fixture"), "model", std::nullopt},
        std::make_shared<CurlFetchTransport>()), retry);
    std::vector<AgentStreamChunk> chunks;
    stream(AgentStreamRequest{}, [&](const auto& chunk) {
      chunks.push_back(chunk);
      if (chunks.size() == 1 && chunk.text == "hi") received.set_value();
      return true;
    });
    server.stop();
    CHECK(before_done);
    CHECK_EQ_INT(server.requests().size(), 2);
    CHECK(delays == std::vector<std::uint64_t>{1000});
    CHECK_EQ_INT(chunks.size(), 2);
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
  }

  {
    CancellationToken cancelled;
    cancelled.cancel();
    int judgments = 0;
    CurlTransportOptions options;
    options.egress = [&](const EgressRequest&) {
      ++judgments;
      return HookDecision::kDeny;
    };
    const auto result = attempt(options, "http://localhost/", &cancelled);
    CHECK(result.ok && result.capture.aborted);
    CHECK_EQ_INT(judgments, 0);
    CurlFetchTransport transport(options);
    FetchRequest request;
    request.url = "http://localhost/";
    request.token = &cancelled;
    const auto collected = perform_collect(transport, request);
    CHECK(!collected.ok() && collected.error().code == "aborted");
  }

  {
    zp_test::StandinServer server([](auto, const auto& req, auto& conn) {
      if (req.target == "/done") {
        conn.send_all(zp_test::http_ok_sse("ok"));
        return;
      }
      const bool loop = req.target == "/loop";
      conn.send_all(zp_test::http_error(loop ? 302 : 300, "",
          {{"Location", loop ? "/loop" : "/done"}}));
    });
    CHECK(server.start());
    auto response = attempt({}, server.base_url() + "/start");
    CHECK(response.ok && response.capture.status == 200);
    const auto count = server.requests().size();
    CHECK(!attempt({}, server.base_url() + "/loop").ok);
    CHECK_EQ_INT(server.requests().size() - count, 6);
  }

  return zp_test::finish("fetch_transport_spec");
}
