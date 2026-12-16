#pragma once

// Model option decoration (TS model-catalog.ts, P8): models-dev
// metadata lookup with free-variant aliases, canonical entries, a
// maker-prefix guard, spelling normalization and listed-bare-id
// exclusions, then context/price/effort formatting.
//
// The generated models-dev data module has no C++ counterpart; the
// metadata tables are injected as ModelCatalogData by the application
// (see README) while the lookup and formatting rules stay here.

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace zeta::providers {

struct ModelMeta {
  std::string id;
  std::string provider;
  std::optional<std::string> canonical;
  std::optional<std::pair<double, double>> cost;
  int context = 0;
  std::vector<std::string> effort;
  std::optional<bool> reasoning;
  std::vector<std::string> input;
};

struct ModelCatalogData {
  // Ordered records: order is observable through CANONICAL_SAME and
  // SAME_SPELLINGS first-wins rules.
  std::vector<std::pair<std::string, ModelMeta>> modelsDev;
  std::vector<std::pair<std::string, ModelMeta>> canonicalMeta;
  std::vector<std::pair<std::string, ModelMeta>> freeVariantAliases;
  std::vector<std::string> listedBareIds;
};

struct ModelOption {
  std::string value;
  std::string name;
  std::string context;
  std::string price;
  std::vector<std::string> effort;
  bool reasoning = false;
  bool vision = false;
  std::string group;
};

std::vector<ModelOption> decorate_models(
    const std::vector<std::string>& live_ids,
    const ModelCatalogData& data = {});

}  // namespace zeta::providers
