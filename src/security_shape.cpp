#include "zeta/providers/fetch.hpp"
#include "zeta_security/credential_store.hpp"
#include "zeta_security/hooks.hpp"

// Compile-time shape agreement with the pinned security headers:
// egress request fields and hook decision values mirror the
// security shapes; the security library itself is never linked.

static_assert(std::is_same_v<
    decltype(zeta::providers::EgressRequest::destination),
    decltype(zeta::security::EgressRequest::destination)>);
static_assert(std::is_same_v<
    decltype(zeta::providers::EgressRequest::operation),
    decltype(zeta::security::EgressRequest::operation)>);
static_assert(std::is_same_v<
    decltype(zeta::providers::EgressRequest::payload_bytes),
    decltype(zeta::security::EgressRequest::payload_bytes)>);
static_assert(static_cast<int>(zeta::providers::HookDecision::kAllow) ==
              static_cast<int>(zeta::security::HookDecision::kAllow));
static_assert(static_cast<int>(zeta::providers::HookDecision::kDeny) ==
              static_cast<int>(zeta::security::HookDecision::kDeny));
static_assert(std::is_same_v<
    decltype(std::declval<const zeta::providers::SecretString&>().size()),
    decltype(std::declval<const zeta::security::SecretBytes&>().size())>);
