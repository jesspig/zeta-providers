#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "zeta/providers/dispatch.hpp"

#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "zeta/providers/adapters.hpp"
#include "zeta/providers/catalog.hpp"
#include "zeta/providers/registry.hpp"
#include "zeta/providers/retry.hpp"

namespace zeta::providers {

namespace {

const ProviderInfo* find_provider(const std::string& id) {
  for (const auto& provider : catalog_providers()) {
    if (provider.id == id) return &provider;
  }
  return nullptr;
}

std::string strip_trailing_slashes(std::string base) {
  while (!base.empty() && base.back() == 47) base.pop_back();
  return base;
}

std::string join_ids(const std::vector<std::string>& ids) {
  std::string joined;
  bool first = true;
  for (const auto& id : ids) {
    if (!first) joined += ", ";
    first = false;
    joined += id;
  }
  return joined;
}

std::string env_name_for(const std::string& provider) {
  static const std::map<std::string, std::string> kTable = {
      {"openai", "OPENAI_API_KEY"},
      {"openai-responses", "OPENAI_API_KEY"},
      {"anthropic", "ANTHROPIC_API_KEY"},
      {"google", "GOOGLE_API_KEY"},
      {"bedrock", "BEDROCK_API_KEY"},
      {"openrouter", "OPENROUTER_API_KEY"},
      {"groq", "GROQ_API_KEY"},
      {"deepseek", "DEEPSEEK_API_KEY"},
  };
  const auto it = kTable.find(provider);
  return it == kTable.end() ? std::string("ZETA_API_KEY") : it->second;
}

std::optional<std::string> env_value(const char* name) {
  const char* raw = std::getenv(name);
  if (raw == nullptr) return std::nullopt;
  return std::string(raw);
}

AgentStreamError make_error(std::string code, std::string message) {
  AgentStreamError error;
  error.code = std::move(code);
  error.message = std::move(message);
  return error;
}

Result<SecretString> resolve_credential(const ProviderConfig& config,
                                        const std::string& model_name) {
  if (config.credential.has_value()) {
    auto from_hook = (*config.credential)(CredentialRequest{
        config.provider, model_name});
    if (from_hook.has_value() && !from_hook->empty()) {
      return Result<SecretString>(std::move(*from_hook));
    }
  }
  if (config.apiKey.has_value() && !config.apiKey->empty()) {
    return Result<SecretString>(SecretString(std::string(config.apiKey->view())));
  }
  const std::string env_name = env_name_for(config.provider);
  std::optional<std::string> from_env = env_value(env_name.c_str());
  if (!from_env.has_value() || from_env->empty()) {
    from_env = env_value("ZETA_API_KEY");
  }
  if (!from_env.has_value() || from_env->empty()) {
    return Result<SecretString>(make_error(
        "MISSING_API_KEY",
        "MISSING_API_KEY: 请设置 " + env_name +
            " 或 ZETA_API_KEY（凭据走环境变量，不入仓库）"));
  }
  return Result<SecretString>(SecretString(std::move(*from_env)));
}

}  // namespace

Result<AgentStreamFn> create_provider_stream_fn(
    const ProviderConfig& config,
    const std::shared_ptr<FetchTransport>& transport) {
  const ProviderInfo* info = find_provider(config.provider);
  if (info == nullptr) {
    std::vector<std::string> ids;
    for (const auto& provider : catalog_providers()) ids.push_back(provider.id);
    return Result<AgentStreamFn>(make_error(
        "UNKNOWN_PROVIDER",
        "UNKNOWN_PROVIDER: " + config.provider + "（可用：" + join_ids(ids) +
            "）"));
  }
  const Result<AdapterFactory> adapter = resolve_provider_adapter(info->api);
  if (!adapter.ok()) return Result<AgentStreamFn>(adapter.error());

  std::vector<Model> models;
  for (const auto& model : catalog_models()) {
    if (model.provider == config.provider) models.push_back(model);
  }
  const ModelRegistry registry(std::move(models));
  const Model* model = registry.resolve(config.model);
  if (model == nullptr) {
    return Result<AgentStreamFn>(
        make_error("UNKNOWN_MODEL", "UNKNOWN_MODEL: " + config.model));
  }

  std::string base_url;
  if (config.baseUrl.has_value()) {
    base_url = *config.baseUrl;
  } else if (const auto from_env = env_value("ZETA_BASE_URL");
             from_env.has_value()) {
    base_url = *from_env;
  } else {
    base_url = info->defaultBaseUrl;
  }
  base_url = strip_trailing_slashes(std::move(base_url));

  Result<SecretString> credential = resolve_credential(config, model->name);
  if (!credential.ok()) return Result<AgentStreamFn>(credential.error());

  std::shared_ptr<FetchTransport> effective_transport = transport;
  if (config.egress.has_value()) {
    effective_transport = with_egress_judge(effective_transport, *config.egress);
  }

  AgentStreamFn stream = adapter.value()(
      AdapterConfig{base_url, std::move(credential.value()), model->name,
                    config.provider},
      effective_transport);
  if (config.retry.has_value()) {
    stream = with_provider_retry(std::move(stream), *config.retry);
  }
  return Result<AgentStreamFn>(std::move(stream));
}

}  // namespace zeta::providers
