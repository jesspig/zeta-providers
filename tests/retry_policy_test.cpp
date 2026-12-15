#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

int main() {
  using zeta::providers::RetryPolicy;
  using zeta::providers::compute_retry_delay_ms;
  using zeta::providers::retry_policy_valid;

  RetryPolicy policy;
  policy.base_delay_ms = 100;
  policy.max_delay_ms = 5000;
  policy.multiplier = 2.0;
  CHECK(retry_policy_valid(policy));
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 1, std::nullopt), 100);
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 2, std::nullopt), 200);
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 3, std::nullopt), 400);
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 4, std::nullopt), 800);

  // Exponential growth is capped at max_delay_ms.
  policy.max_delay_ms = 500;
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 10, std::nullopt), 500);
  policy.max_delay_ms = 5000;

  // Retry-After replaces the schedule and is capped separately.
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 1, 2500), 2500);
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 3, 2500), 2500);
  policy.retry_after_cap_ms = 2000;
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 1, 2500), 2000);
  policy.retry_after_cap_ms = 30000;

  // Jitter scales the exponential path within the configured ratio.
  policy.jitter_ratio = 0.5;
  policy.jitter_unit = [] { return 1.0; };
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 2, std::nullopt), 300);
  policy.jitter_unit = [] { return 0.0; };
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 2, std::nullopt), 100);
  // Retry-After is not jittered.
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 2, 700), 700);
  policy.jitter_ratio = 0.0;
  policy.jitter_unit = nullptr;

  // A failed-attempt index below 1 is treated as the first failure.
  CHECK_EQ_INT(compute_retry_delay_ms(policy, 0, std::nullopt), 100);

  // Fail-closed validation.
  RetryPolicy invalid = policy;
  invalid.max_attempts = 0;
  CHECK(!retry_policy_valid(invalid));
  invalid = policy;
  invalid.multiplier = 0.5;
  CHECK(!retry_policy_valid(invalid));
  invalid = policy;
  invalid.jitter_ratio = 1.5;
  CHECK(!retry_policy_valid(invalid));
  invalid = policy;
  invalid.jitter_ratio = -0.1;
  CHECK(!retry_policy_valid(invalid));

  return zp_test::finish("retry_policy");
}