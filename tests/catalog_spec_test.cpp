#include "test_util.hpp"
#include "zeta/providers/catalog.hpp"
#include "zeta/providers/registry.hpp"

#include <string>
#include <vector>

namespace {

using namespace zeta::providers;

bool has_provider(const std::string& id) {
  for (const auto& provider : catalog_providers()) {
    if (provider.id == id) return true;
  }
  return false;
}

}  // namespace

int main() {
  // catalog.spec: the C++ table mirrors catalog.source.json.
  {
    CHECK_EQ_INT(kCatalogVersion, 1);
    CHECK_EQ_INT(catalog_providers().size(), 8);
    CHECK_EQ_INT(catalog_models().size(), 16);
    for (const char* id : {"openai", "openai-responses", "anthropic",
                           "google", "bedrock", "openrouter", "groq",
                           "deepseek"}) {
      CHECK(has_provider(id));
    }
    const Model* model = nullptr;
    for (const auto& entry : catalog_models()) {
      if (entry.id == "openai/gpt-4o") model = &entry;
    }
    CHECK(model != nullptr);
    if (model != nullptr) {
      CHECK_STREQ(model->provider, "openai");
      CHECK_STREQ(model->name, "gpt-4o");
      CHECK_STREQ(model->api, "openai-chat");
      CHECK_EQ_INT(model->contextWindow, 128000);
      CHECK_EQ_INT(model->maxOutput, 16384);
    }
  }

  // catalog.spec: resolve by full id, alias and provider-side name.
  {
    const ModelRegistry registry;
    const Model* by_id = registry.resolve("openai/gpt-4o");
    CHECK(by_id != nullptr && by_id->name == "gpt-4o");
    const Model* anthropic = registry.resolve("anthropic/claude-sonnet-4-5");
    CHECK(anthropic != nullptr && anthropic->provider == "anthropic");
    const Model* google = registry.resolve("google/gemini-2.5-pro");
    CHECK(google != nullptr && google->api == "google-generate");
    const Model* alias = registry.resolve("sonnet");
    CHECK(alias != nullptr && alias->id == "anthropic/claude-sonnet-4-5");
    const Model* mini = registry.resolve("gpt-4o-mini");
    CHECK(mini != nullptr && mini->id == "openai/gpt-4o-mini");
    const Model* r1 = registry.resolve("r1");
    CHECK(r1 != nullptr && r1->id == "deepseek/deepseek-reasoner");
    const Model* flash = registry.resolve("gemini-2.5-flash");
    CHECK(flash != nullptr && flash->id == "google/gemini-2.5-flash");
    CHECK(registry.resolve("does-not-exist") == nullptr);
    CHECK(registry.resolve("") == nullptr);
    // Exact id lookup is case-sensitive first, then case-folded.
    CHECK(registry.resolve("SONNET") != nullptr);
  }

  // catalog.spec: list filters by provider and input modality.
  {
    const ModelRegistry registry;
    ModelListOptions options;
    options.provider = "openai";
    const auto openai = registry.list(options);
    CHECK_EQ_INT(openai.size(), 2);
    for (const auto& model : openai) CHECK_STREQ(model.provider, "openai");
    ModelListOptions image;
    image.input = "image";
    const auto vision = registry.list(image);
    CHECK_EQ_INT(vision.size(), 10);
  }

  // catalog.spec: duplicate aliases keep the first registration.
  {
    std::vector<Model> models;
    models.push_back(Model{"p/a", "openai", "a", {"x"}, 1, 1, {"text"},
                           "openai-chat"});
    models.push_back(Model{"p/b", "groq", "b", {"x"}, 1, 1, {"text"},
                           "openai-chat"});
    const ModelRegistry registry(models);
    const Model* resolved = registry.resolve("x");
    CHECK(resolved != nullptr && resolved->id == "p/a");
    const auto& duplicates = registry.duplicate_aliases();
    CHECK_EQ_INT(duplicates.size(), 1);
    if (!duplicates.empty()) CHECK_STREQ(duplicates[0], "x");
  }

  return zp_test::finish("catalog_spec");
}
