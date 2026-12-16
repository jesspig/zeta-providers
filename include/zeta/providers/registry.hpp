#pragma once

// Model registry (TS registry.ts): resolve by exact id,
// case-folded id, alias, then provider-side name; duplicate
// aliases never overwrite the first registration.

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "zeta/providers/catalog.hpp"

namespace zeta::providers {

struct ModelListOptions {
  std::optional<std::string> provider;
  std::optional<std::string> input;
};

class ModelRegistry {
 public:
  explicit ModelRegistry(std::vector<Model> models = catalog_models());

  [[nodiscard]] const Model* resolve(std::string_view reference) const;
  [[nodiscard]] std::vector<Model> list(const ModelListOptions& options = {}) const;
  [[nodiscard]] const std::vector<std::string>& duplicate_aliases() const noexcept {
    return duplicate_aliases_;
  }

 private:
  std::vector<Model> models_;
  std::unordered_map<std::string, const Model*> by_id_;
  std::unordered_map<std::string, const Model*> by_alias_;
  std::unordered_map<std::string, const Model*> by_name_;
  std::vector<std::string> duplicate_aliases_;
};

}  // namespace zeta::providers