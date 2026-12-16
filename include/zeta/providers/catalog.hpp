#pragma once

// Built-in provider/model catalog (TS catalog.generated, generated
// from catalog.source.json; values translated verbatim).

#include <string>
#include <vector>

namespace zeta::providers {

inline constexpr int kCatalogVersion = 1;

struct ProviderInfo {
  std::string id;
  std::string name;
  std::string defaultBaseUrl;
  std::string api;
};

struct Model {
  std::string id;
  std::string provider;
  std::string name;
  std::vector<std::string> aliases;
  int contextWindow = 0;
  int maxOutput = 0;
  std::vector<std::string> input;
  std::string api;
};

const std::vector<ProviderInfo>& catalog_providers();
const std::vector<Model>& catalog_models();

}  // namespace zeta::providers