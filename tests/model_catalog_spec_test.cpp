#include "test_util.hpp"
#include "zeta/providers/model_catalog.hpp"

#include <string>
#include <utility>
#include <vector>

namespace {

using namespace zeta::providers;

ModelMeta meta(std::string id, std::string provider) {
  ModelMeta value;
  value.id = std::move(id);
  value.provider = std::move(provider);
  return value;
}

ModelCatalogData sample_data() {
  ModelCatalogData data;
  ModelMeta alpha = meta("acme/alpha-1", "acme");
  alpha.context = 12345;
  alpha.cost = std::pair<double, double>{1, 2};
  alpha.effort = {"high", "low", "bogus", "none"};
  alpha.reasoning = true;
  alpha.input = {"text", "image"};
  data.modelsDev.push_back({"acme/alpha-1", alpha});

  ModelMeta free = meta("acme/alpha-1-free", "acme");
  free.context = 5000;
  free.cost = std::pair<double, double>{9, 9};
  data.freeVariantAliases.push_back({"alpha-free", free});

  ModelMeta canonical = meta("acme/alpha-latest", "acme");
  canonical.context = 200000;
  data.canonicalMeta.push_back({"acme/alpha-latest", canonical});

  ModelMeta beta_exact = meta("beta-1", "beta");
  beta_exact.context = 1000;
  beta_exact.canonical = std::string("other/beta-1");
  data.modelsDev.push_back({"beta-1", beta_exact});
  ModelMeta beta_canonical = meta("beta-canonical", "beta");
  beta_canonical.context = 3000;
  data.canonicalMeta.push_back({"beta-1", beta_canonical});

  ModelMeta gamma = meta("gamma-2.5", "gamma");
  gamma.context = 7000;
  data.modelsDev.push_back({"gamma-2.5", gamma});

  ModelMeta eps = meta("eps", "eps");
  eps.context = 4000;
  data.modelsDev.push_back({"eps", eps});

  data.listedBareIds.push_back("delta-1");
  return data;
}

const ModelOption* find_option(const std::vector<ModelOption>& options,
                               const std::string& value) {
  for (const auto& option : options) {
    if (option.value == value) return &option;
  }
  return nullptr;
}

}  // namespace

int main() {
  const ModelCatalogData data = sample_data();
  const auto options = decorate_models(
      {"acme/alpha-1", "alpha-free", "acme/alpha-latest", "beta-1",
       "gamma-2-5", "eps-20240101", "delta-1", "mystery"},
      data);
  CHECK_EQ_INT(options.size(), 8);

  // Exact metadata: context 1000-rounding, $in/out, effort order, flags.
  {
    const ModelOption* alpha = find_option(options, "acme/alpha-1");
    CHECK(alpha != nullptr);
    if (alpha != nullptr) {
      CHECK_STREQ(alpha->name, "alpha-1");
      CHECK_STREQ(alpha->context, "12K");
      CHECK_STREQ(alpha->price, "$1/2");
      CHECK_EQ_INT(alpha->effort.size(), 4);
      if (alpha->effort.size() == 4) {
        CHECK_STREQ(alpha->effort[0], "none");
        CHECK_STREQ(alpha->effort[1], "low");
        CHECK_STREQ(alpha->effort[2], "high");
        CHECK_STREQ(alpha->effort[3], "bogus");
      }
      CHECK(alpha->reasoning);
      CHECK(alpha->vision);
      CHECK_STREQ(alpha->group, "acme");
    }
  }

  // Free variant alias overrides cost to zero.
  {
    const ModelOption* free = find_option(options, "alpha-free");
    CHECK(free != nullptr);
    if (free != nullptr) {
      CHECK_STREQ(free->price, "free");
      CHECK_STREQ(free->context, "5K");
    }
  }

  // Canonical entry used when no exact metadata exists.
  {
    const ModelOption* latest = find_option(options, "acme/alpha-latest");
    CHECK(latest != nullptr);
    if (latest != nullptr) CHECK_STREQ(latest->context, "200K");
  }

  // Maker-prefix mismatch skips the exact entry, so canonical wins.
  {
    const ModelOption* beta = find_option(options, "beta-1");
    CHECK(beta != nullptr);
    if (beta != nullptr) CHECK_STREQ(beta->context, "3K");
  }

  // Spelling normalization finds "gamma-2.5" from "gamma-2-5".
  {
    const ModelOption* gamma = find_option(options, "gamma-2-5");
    CHECK(gamma != nullptr);
    if (gamma != nullptr) {
      CHECK_STREQ(gamma->group, "gamma");
      CHECK_STREQ(gamma->context, "7K");
    }
  }

  // Trailing 8-digit date suffix is stripped before spelling lookup.
  {
    const ModelOption* eps = find_option(options, "eps-20240101");
    CHECK(eps != nullptr);
    if (eps != nullptr) CHECK_STREQ(eps->group, "eps");
  }

  // Listed bare ids and unknown ids fall back to the Custom shape.
  for (const char* id : {"delta-1", "mystery"}) {
    const ModelOption* custom = find_option(options, id);
    CHECK(custom != nullptr);
    if (custom != nullptr) {
      CHECK_STREQ(custom->context, "-");
      CHECK_STREQ(custom->price, "-");
      CHECK_EQ_INT(custom->effort.size(), 0);
      CHECK(!custom->reasoning);
      CHECK(!custom->vision);
      CHECK_STREQ(custom->group, "Custom");
    }
  }

  // Token formatting boundaries.
  {
    ModelCatalogData boundary;
    ModelMeta small = meta("small", "p");
    small.context = 999;
    boundary.modelsDev.push_back({"small", small});
    ModelMeta zero = meta("zero", "p");
    zero.context = 0;
    boundary.modelsDev.push_back({"zero", zero});
    ModelMeta half = meta("half", "p");
    half.context = 1500;
    boundary.modelsDev.push_back({"half", half});
    const auto formatted = decorate_models({"small", "zero", "half"}, boundary);
    CHECK_STREQ(find_option(formatted, "small")->context, "999");
    CHECK_STREQ(find_option(formatted, "zero")->context, "-");
    CHECK_STREQ(find_option(formatted, "half")->context, "2K");
  }

  return zp_test::finish("model_catalog_spec");
}
