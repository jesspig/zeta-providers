#include "fake_transport.hpp"
#include "test_util.hpp"
#include "zeta/providers/discovery.hpp"

#include <string>
#include <vector>

namespace {

using namespace zeta::providers;

std::optional<std::string> header_value(const FetchRequest& request,
                                         const std::string& name) {
  for (const auto& header : request.headers) {
    if (header.first == name) return header.second;
  }
  return std::nullopt;
}

}  // namespace

int main() {
  // model-discovery.spec: data[].id parsed and de-duplicated, Bearer auth,
  // trailing slash removed from the base URL.
  {
    zp_test::FakeTransport fake;
    fake.body = "{\"data\":[{\"id\":\"m1\"},{\"id\":\"m2\"},{\"id\":\"m1\"},{\"id\":5}]}";
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1/";
    config.apiKey = SecretString("k-1");
    const auto result = fetch_model_ids(config, fake);
    CHECK(result.ok());
    if (result.ok()) {
      CHECK_EQ_INT(result.value().size(), 2);
      if (result.value().size() == 2) {
        CHECK_STREQ(result.value()[0], "m1");
        CHECK_STREQ(result.value()[1], "m2");
      }
    }
    CHECK_STREQ(fake.captured.url, "https://api.test/v1/models");
    CHECK_STREQ(header_value(fake.captured, "Authorization").value_or(""),
                "Bearer k-1");
  }

  // model-discovery.spec: non-2xx surfaces the status and never the key.
  {
    zp_test::FakeTransport fake;
    fake.status = 401;
    fake.body = "denied";
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1";
    config.apiKey = SecretString("secret");
    const auto result = fetch_model_ids(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("MODELS_HTTP_401") != std::string::npos);
    CHECK(result.error().message.find("请检查 API Key") != std::string::npos);
    CHECK(result.error().message.find("secret") == std::string::npos);
  }
  {
    zp_test::FakeTransport fake;
    fake.status = 429;
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1";
    config.apiKey = SecretString("k");
    const auto result = fetch_model_ids(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("请求被限流") != std::string::npos);
  }
  {
    zp_test::FakeTransport fake;
    fake.status = 404;
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1";
    config.apiKey = SecretString("k");
    const auto result = fetch_model_ids(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("端点 /models") != std::string::npos);
  }

  // model-discovery.spec: an empty list is an error, not a silent fallback.
  {
    zp_test::FakeTransport fake;
    fake.body = "{\"data\":[]}";
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1";
    config.apiKey = SecretString("k");
    const auto result = fetch_model_ids(config, fake);
    CHECK(!result.ok());
    CHECK(result.error().message.find("MODELS_EMPTY") != std::string::npos);
  }

  // Missing credential is rejected before any request.
  {
    zp_test::FakeTransport fake;
    ModelDiscoveryConfig config;
    config.baseUrl = "https://api.test/v1";
    const auto result = fetch_model_ids(config, fake);
    CHECK(!result.ok());
    CHECK_STREQ(result.error().code, "MODELS_CREDENTIAL_REQUIRED");
    CHECK_EQ_INT(fake.calls, 0);
  }

  return zp_test::finish("discovery_spec");
}
