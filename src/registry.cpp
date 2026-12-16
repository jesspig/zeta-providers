#include "zeta/providers/registry.hpp"

#include <algorithm>
#include <cctype>

namespace zeta::providers {

namespace {

std::string lower_copy(std::string_view text) {
  std::string lowered(text);
  std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return lowered;
}

}  // namespace

ModelRegistry::ModelRegistry(std::vector<Model> models) : models_(std::move(models)) {
  for (const auto& model : models_) {
    by_id_[model.id] = &model;
    const std::string name_key = lower_copy(model.name);
    if (by_name_.find(name_key) == by_name_.end()) {
      by_name_[name_key] = &model;
    }
    for (const auto& alias : model.aliases) {
      const std::string key = lower_copy(alias);
      if (by_alias_.find(key) != by_alias_.end()) {
        duplicate_aliases_.push_back(alias);
        continue;
      }
      by_alias_[key] = &model;
    }
  }
}

const Model* ModelRegistry::resolve(std::string_view reference) const {
  if (reference.empty()) return nullptr;
  const std::string key = lower_copy(reference);
  const auto exact = by_id_.find(std::string(reference));
  if (exact != by_id_.end()) return exact->second;
  const auto folded = by_id_.find(key);
  if (folded != by_id_.end()) return folded->second;
  const auto alias = by_alias_.find(key);
  if (alias != by_alias_.end()) return alias->second;
  const auto name = by_name_.find(key);
  if (name != by_name_.end()) return name->second;
  return nullptr;
}

std::vector<Model> ModelRegistry::list(const ModelListOptions& options) const {
  std::vector<Model> out;
  for (const auto& model : models_) {
    if (options.provider.has_value() && model.provider != *options.provider) {
      continue;
    }
    if (options.input.has_value() &&
        std::find(model.input.begin(), model.input.end(), *options.input) ==
            model.input.end()) {
      continue;
    }
    out.push_back(model);
  }
  return out;
}

}  // namespace zeta::providers