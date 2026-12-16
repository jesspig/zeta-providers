#include "zeta/providers/model_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <map>
#include <unordered_map>

#include "js_value.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

namespace {

const std::vector<std::string>& effort_order() {
  static const std::vector<std::string> order = {
      "none", "minimal", "low", "medium", "high", "xhigh", "max"};
  return order;
}

std::string bare_of(const std::string& id) {
  const std::size_t slash = id.rfind(47);
  return slash == std::string::npos ? id : id.substr(slash + 1);
}

std::string trim_lower(std::string text) {
  std::size_t first = 0;
  while (first < text.size() &&
         std::isspace(static_cast<unsigned char>(text[first]))) {
    ++first;
  }
  std::size_t last = text.size();
  while (last > first &&
         std::isspace(static_cast<unsigned char>(text[last - 1]))) {
    --last;
  }
  std::string out = text.substr(first, last - first);
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string replace_all(std::string text, const std::string& from,
                        const std::string& to) {
  if (from.empty()) return text;
  std::size_t pos = 0;
  while ((pos = text.find(from, pos)) != std::string::npos) {
    text.replace(pos, from.size(), to);
    pos += to.size();
  }
  return text;
}

bool ends_with_digits(const std::string& text, std::size_t count) {
  if (text.size() < count) return false;
  for (std::size_t i = text.size() - count; i < text.size(); ++i) {
    if (text[i] < 48 || text[i] > 57) return false;
  }
  return true;
}

// TS sameModel: normalize spelling so near-identical ids collide.
std::string same_model(const std::string& id) {
  std::string key = trim_lower(id);
  const std::size_t slash = key.rfind(47);
  if (slash != std::string::npos) key = key.substr(slash + 1);
  std::string collapsed;
  for (std::size_t i = 0; i < key.size(); ++i) {
    const char ch = key[i];
    if (ch == 32 || ch == 9 || ch == 10 || ch == 13 || ch == 95 ||
        ch == 11 || ch == 12) {
      if (collapsed.empty() || collapsed.back() != 45) collapsed.push_back(45);
    } else {
      collapsed.push_back(ch);
    }
  }
  key = std::move(collapsed);
  while (key.find("--") != std::string::npos) {
    key = replace_all(std::move(key), "--", "-");
  }
  while (!key.empty() && key.front() == 45) key.erase(key.begin());
  while (!key.empty() && key.back() == 45) key.pop_back();
  std::string dotted;
  for (std::size_t i = 0; i < key.size(); ++i) {
    const char ch = key[i];
    if ((ch == 46 || ch == 112) && i > 0 && i + 1 < key.size() &&
        key[i - 1] >= 48 && key[i - 1] <= 57 && key[i + 1] >= 48 &&
        key[i + 1] <= 57) {
      dotted.push_back(45);
    } else {
      dotted.push_back(ch);
    }
  }
  key = std::move(dotted);
  if (ends_with_digits(key, 8)) {
    key.erase(key.size() - 8);
    if (!key.empty() && (key.back() == 45 || key.back() == 64)) key.pop_back();
  }
  while (!key.empty() && key.back() == 45) key.pop_back();
  return key;
}

// Ordered record with JS object lookup semantics (last value wins,
// first insertion position kept).
class OrderedMeta {
 public:
  void add(const std::string& key, ModelMeta value) {
    const auto it = index_.find(key);
    if (it != index_.end()) {
      entries_[it->second].second = std::move(value);
      return;
    }
    index_.emplace(key, entries_.size());
    entries_.emplace_back(key, std::move(value));
  }
  const ModelMeta* find(const std::string& key) const {
    const auto it = index_.find(key);
    return it == index_.end() ? nullptr : &entries_[it->second].second;
  }
  const std::vector<std::pair<std::string, ModelMeta>>& entries() const {
    return entries_;
  }

 private:
  std::vector<std::pair<std::string, ModelMeta>> entries_;
  std::unordered_map<std::string, std::size_t> index_;
};

OrderedMeta ordered(const std::vector<std::pair<std::string, ModelMeta>>& in) {
  OrderedMeta out;
  for (const auto& entry : in) out.add(entry.first, entry.second);
  return out;
}

std::map<std::string, std::string> same_spellings(const OrderedMeta& models) {
  std::map<std::string, std::map<std::string, int>> counts;
  for (const auto& entry : models.entries()) {
    const std::string key = same_model(entry.second.id);
    if (key.empty()) continue;
    counts[key][entry.second.id] += 1;
  }
  std::map<std::string, std::string> out;
  for (const auto& [key, by_spell] : counts) {
    if (by_spell.size() != 1) continue;
    out[key] = by_spell.begin()->first;
  }
  return out;
}

std::map<std::string, std::string> canonical_same(const OrderedMeta& canonical) {
  std::map<std::string, std::string> out;
  for (const auto& [key, meta] : canonical.entries()) {
    (void)meta;
    const std::string normalized = same_model(key);
    if (!normalized.empty() && out.find(normalized) == out.end()) {
      out[normalized] = key;
    }
  }
  return out;
}

std::string format_tokens(int tokens) {
  if (tokens <= 0) return "-";
  if (tokens < 1000) return std::to_string(tokens);
  const long long thousands =
      static_cast<long long>(std::floor(tokens / 1000.0 + 0.5));
  return std::to_string(thousands) + "K";
}

std::string js_number(double value) {
  return detail::js_string(zeta::runtime::Value::f64(value));
}

std::string format_price(const ModelMeta& meta) {
  if (!meta.cost.has_value()) return "-";
  const double input = meta.cost->first;
  const double output = meta.cost->second;
  if (input == 0 && output == 0) return "free";
  return "$" + js_number(input) + "/" + js_number(output);
}

std::vector<std::string> normalize_effort(
    const std::vector<std::string>& effort) {
  std::vector<std::string> out = effort;
  const auto rank = [](const std::string& value) {
    const auto& order = effort_order();
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (order[i] == value) return static_cast<int>(i);
    }
    return 99;
  };
  std::stable_sort(out.begin(), out.end(),
                   [&rank](const std::string& a, const std::string& b) {
                     return rank(a) < rank(b);
                   });
  return out;
}

bool contains(const std::vector<std::string>& values,
              const std::string& wanted) {
  return std::find(values.begin(), values.end(), wanted) != values.end();
}

struct LookupTables {
  OrderedMeta models;
  OrderedMeta canonical;
  OrderedMeta free_variants;
  std::vector<std::string> listed;
  std::map<std::string, std::string> spellings;
  std::map<std::string, std::string> canonical_same;
};

LookupTables build(const ModelCatalogData& data) {
  LookupTables tables;
  tables.models = ordered(data.modelsDev);
  tables.canonical = ordered(data.canonicalMeta);
  tables.free_variants = ordered(data.freeVariantAliases);
  tables.listed = data.listedBareIds;
  tables.spellings = same_spellings(tables.models);
  tables.canonical_same = canonical_same(tables.canonical);
  return tables;
}

std::optional<ModelMeta> lookup_meta(const std::string& id,
                                     const LookupTables& tables) {
  const std::string bare = bare_of(id);
  if (const ModelMeta* free_variant = tables.free_variants.find(bare)) {
    ModelMeta meta = *free_variant;
    meta.cost = std::pair<double, double>{0, 0};
    return meta;
  }
  const ModelMeta* canonical = tables.canonical.find(id);
  if (canonical == nullptr) canonical = tables.canonical.find(bare);
  const ModelMeta* exact = tables.models.find(bare);
  if (exact == nullptr) exact = tables.models.find(id);
  std::optional<std::string> maker_prefix;
  if (exact != nullptr && exact->canonical.has_value()) {
    const std::size_t slash = exact->canonical->find(47);
    if (slash != std::string::npos) {
      maker_prefix = exact->canonical->substr(0, slash);
    }
  }
  if (exact != nullptr &&
      (!maker_prefix.has_value() || *maker_prefix == exact->provider)) {
    return *exact;
  }
  if (canonical != nullptr) return *canonical;
  const auto canon_same = tables.canonical_same.find(same_model(id));
  if (canon_same != tables.canonical_same.end()) {
    if (const ModelMeta* meta = tables.canonical.find(canon_same->second)) {
      return *meta;
    }
  }
  if (exact != nullptr) return *exact;
  if (contains(tables.listed, bare)) return std::nullopt;
  const auto spelling = tables.spellings.find(same_model(id));
  if (spelling == tables.spellings.end()) return std::nullopt;
  const ModelMeta* meta = tables.models.find(spelling->second);
  if (meta == nullptr) return std::nullopt;
  return *meta;
}

}  // namespace

std::vector<ModelOption> decorate_models(
    const std::vector<std::string>& live_ids,
    const ModelCatalogData& data) {
  const LookupTables tables = build(data);
  std::vector<ModelOption> options;
  options.reserve(live_ids.size());
  for (const auto& id : live_ids) {
    const std::optional<ModelMeta> meta = lookup_meta(id, tables);
    ModelOption option;
    option.value = id;
    option.name = bare_of(id);
    if (!meta.has_value()) {
      option.context = "-";
      option.price = "-";
      option.group = "Custom";
      options.push_back(std::move(option));
      continue;
    }
    option.context = format_tokens(meta->context);
    option.price = format_price(*meta);
    option.effort = normalize_effort(meta->effort);
    option.reasoning = meta->reasoning.value_or(false);
    option.vision = contains(meta->input, "image");
    option.group = meta->provider;
    options.push_back(std::move(option));
  }
  return options;
}

}  // namespace zeta::providers
