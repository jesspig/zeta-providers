#include "zeta/providers/client.hpp"
#include "zeta_security/credential_store.hpp"
#include "zeta_security/hooks.hpp"

// Compile-time shape agreement with the pinned security headers
// (IF-02): this library consumes the hook shapes, never the
// security implementation. If a future security pin changes a
// field type, this translation unit fails to build.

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
