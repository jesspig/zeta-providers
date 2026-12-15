#include "zeta/providers/client.hpp"

#if defined(ZETA_PROVIDERS_HAVE_CA_BUNDLE)
#include "zeta_providers_ca_bundle.hpp"
#endif

namespace zeta::providers {

std::string_view embedded_ca_pem() noexcept {
#if defined(ZETA_PROVIDERS_HAVE_CA_BUNDLE)
  return std::string_view(ZETA_PROVIDERS_CA_BUNDLE_LITERAL);
#else
  return std::string_view{};
#endif
}

}  // namespace zeta::providers
