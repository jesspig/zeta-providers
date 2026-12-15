#include "zeta/providers/client.hpp"

#include <algorithm>
#include <cmath>

namespace zeta::providers {

bool retry_policy_valid(const RetryPolicy& policy) noexcept {
  if (policy.max_attempts < 1) return false;
  if (policy.multiplier < 1.0) return false;
  if (!(policy.jitter_ratio >= 0.0) || policy.jitter_ratio > 1.0) return false;
  return true;
}

std::uint64_t compute_retry_delay_ms(const RetryPolicy& policy,
                                     int failed_attempt,
                                     std::optional<std::uint64_t> retry_after_ms) {
  if (retry_after_ms.has_value()) {
    return std::min(*retry_after_ms, policy.retry_after_cap_ms);
  }
  const int attempt = std::max(failed_attempt, 1);
  double delay = static_cast<double>(policy.base_delay_ms) *
                 std::pow(policy.multiplier, static_cast<double>(attempt - 1));
  if (policy.jitter_ratio > 0.0 && policy.jitter_unit) {
    double unit = policy.jitter_unit();
    if (!(unit >= 0.0)) unit = 0.0;
    if (unit > 1.0) unit = 1.0;
    delay *= 1.0 + policy.jitter_ratio * (2.0 * unit - 1.0);
  }
  if (!(delay >= 0.0)) delay = 0.0;
  const double capped = std::min(delay, static_cast<double>(policy.max_delay_ms));
  return static_cast<std::uint64_t>(capped);
}

}  // namespace zeta::providers