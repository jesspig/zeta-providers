#include "zeta/providers/discovery.hpp"

#include <algorithm>

#include "zeta/runtime/json.hpp"

namespace zeta::providers {

namespace {

std::string strip_trailing_slashes(std::string base) {
  while (!base.empty() && base.back() == 47) base.pop_back();
  return base;
}

AgentStreamError make_error(std::string code, std::string message) {
  AgentStreamError error;
  error.code = std::move(code);
  error.message = std::move(message);
  return error;
}

}  // namespace

Result<std::vector<std::string>> fetch_model_ids(
    const ModelDiscoveryConfig& config, FetchTransport& transport) {
  if (!config.apiKey.has_value() || config.apiKey->empty()) {
    return Result<std::vector<std::string>>(make_error(
        "MODELS_CREDENTIAL_REQUIRED", "MODELS_CREDENTIAL_REQUIRED"));
  }
  FetchRequest request;
  request.url = strip_trailing_slashes(config.baseUrl) + "/models";
  request.method = "GET";
  request.headers = {{"Authorization",
                      std::string("Bearer ") +
                          std::string(config.apiKey->view())}};
  const Result<CollectedResponse> response = perform_collect(transport, request);
  if (!response.ok()) {
    return Result<std::vector<std::string>>(response.error());
  }
  const int status = response.value().head.status;
  if (status < 200 || status >= 300) {
    std::string hint;
    if (status == 401) hint = "请检查 API Key";
    else if (status == 429) hint = "请求被限流";
    else if (status == 404) hint = "请检查 Base URL（端点 /models）";
    std::string message = "MODELS_HTTP_" + std::to_string(status);
    if (!hint.empty()) message += " (" + hint + ")";
    return Result<std::vector<std::string>>(
        make_error("MODELS_HTTP_" + std::to_string(status), std::move(message)));
  }
  const auto parsed = zeta::runtime::parse_json(response.value().body);
  if (!parsed.ok()) {
    return Result<std::vector<std::string>>(make_error(
        "MODELS_INVALID_JSON", "MODELS_INVALID_JSON"));
  }
  std::vector<std::string> ids;
  const auto* data = parsed.value->find("data");
  if (data != nullptr && data->is_array()) {
    for (const auto& entry : *data->as_array()) {
      if (!entry.is_object()) continue;
      const auto* id = entry.find("id");
      if (id == nullptr || id->as_string() == nullptr ||
          id->as_string()->empty()) {
        continue;
      }
      if (std::find(ids.begin(), ids.end(), *id->as_string()) == ids.end()) {
        ids.push_back(*id->as_string());
      }
    }
  }
  if (ids.empty()) {
    return Result<std::vector<std::string>>(make_error(
        "MODELS_EMPTY", "MODELS_EMPTY: /models 未返回任何模型 id"));
  }
  return Result<std::vector<std::string>>(std::move(ids));
}

}  // namespace zeta::providers
