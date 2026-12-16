#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

#include <ctime>
#include <string>
#include <vector>

namespace {

using zeta::providers::AgentStreamChunk;
using zeta::providers::AgentStreamError;
using zeta::providers::AgentStreamFn;
using zeta::providers::AgentStreamRequest;
using zeta::providers::AgentStopReason;
using zeta::providers::CancellationToken;
using zeta::providers::ProviderRetryOptions;
using zeta::providers::ProviderStreamException;

std::vector<AgentStreamChunk> collect(const AgentStreamFn& fn,
                                      const AgentStreamRequest& request) {
  std::vector<AgentStreamChunk> chunks;
  fn(request, [&chunks](const AgentStreamChunk& chunk) {
    chunks.push_back(chunk);
    return true;
  });
  return chunks;
}

AgentStreamChunk error_of(const std::string& code, int status = 0) {
  AgentStreamError error;
  error.code = code;
  error.message = "m";
  if (status != 0) error.status = status;
  return AgentStreamChunk::error_chunk(error);
}

AgentStreamChunk error_with_retry_after(double ms) {
  AgentStreamError error;
  error.code = "rate_limit";
  error.message = "limited";
  error.status = 429;
  error.retryAfterMs = ms;
  return AgentStreamChunk::error_chunk(std::move(error));
}

bool last_is_error_with(const std::vector<AgentStreamChunk>& chunks,
                        const std::string& code) {
  if (chunks.empty()) return false;
  const auto& last = chunks.back();
  return last.kind == AgentStreamChunk::Kind::kError && last.error.code == code;
}

}  // namespace

int main() {
  using zeta::providers::classify_provider_error;
  using zeta::providers::parse_retry_after;
  using zeta::providers::parse_retry_after_number;
  using zeta::providers::ProviderErrorKind;

  // retry.spec: classification 429/5xx retryable, 4xx and abort not.
  {
    AgentStreamError e429; e429.status = 429;
    AgentStreamError e503; e503.status = 503;
    AgentStreamError e401; e401.status = 401;
    AgentStreamError e400; e400.status = 400;
    AgentStreamError eabort; eabort.code = "aborted";
    CHECK(classify_provider_error(e429).retryable);
    CHECK(classify_provider_error(e503).retryable);
    CHECK(!classify_provider_error(e401).retryable);
    CHECK(!classify_provider_error(e400).retryable);
    CHECK(classify_provider_error(eabort).kind == ProviderErrorKind::kAborted);
    AgentStreamError policy; policy.code = "content_policy_violation";
    CHECK(classify_provider_error(policy).kind == ProviderErrorKind::kInvalidRequest);
    CHECK(!classify_provider_error(policy).retryable);
  }

  // retry.spec: Retry-After seconds and HTTP date; plus number branch.
  {
    const double now_ms = zeta::providers::now_millis();
    const auto two = parse_retry_after(std::string("2"), now_ms);
    CHECK(two.has_value() && *two == 2000.0);
    const std::time_t target = std::time(nullptr) + 5;
    std::tm tm{};
    gmtime_s(&tm, &target);
    char buffer[64];
    std::strftime(buffer, sizeof(buffer), "%a, %d %b %Y %H:%M:%S GMT", &tm);
    const auto dated = parse_retry_after(std::string(buffer), now_ms);
    CHECK(dated.has_value() && *dated > 3000.0);
    CHECK(!parse_retry_after(std::nullopt, now_ms).has_value());
    CHECK(!parse_retry_after(std::string("  "), now_ms).has_value());
    CHECK(!parse_retry_after(std::string("soon"), now_ms).has_value());
    const auto fractional = parse_retry_after(std::string("1.5"), now_ms);
    CHECK(fractional.has_value() && *fractional == 1500.0);
    const auto numeric = parse_retry_after_number(2.5);
    CHECK(numeric.has_value() && *numeric == 2500.0);
    CHECK(!parse_retry_after_number(-1.0).has_value());
    const auto past = parse_retry_after(
        std::string("Sun, 06 Nov 1994 08:49:37 GMT"), now_ms);
    CHECK(past.has_value() && *past == 0.0);
  }

  const AgentStreamRequest request;

  // retry.spec: pre-emit 429 retries; Retry-After capped by max backoff.
  {
    int attempts = 0;
    std::vector<std::uint64_t> delays;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      if (attempts == 1) {
        (void)sink(error_with_retry_after(60000.0));
      } else {
        (void)sink(AgentStreamChunk::done(AgentStopReason::kStop));
      }
    };
    ProviderRetryOptions options;
    options.maxRetries = 2;
    options.initialDelayMs = 1;
    options.maxBackoffMs = 10;
    options.sleep = [&delays](std::uint64_t ms, const CancellationToken&) {
      delays.push_back(ms);
    };
    const auto chunks = collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK_EQ_INT(attempts, 2);
    CHECK_EQ_INT(delays.size(), 1);
    if (delays.size() == 1) CHECK_EQ_INT(delays[0], 10);
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
  }

  // retry.spec: emitted output is never blindly retried.
  {
    int attempts = 0;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      (void)sink(AgentStreamChunk::text_string("partial"));
      (void)sink(error_of("server", 503));
    };
    ProviderRetryOptions options;
    options.maxRetries = 3;
    options.sleep = [](std::uint64_t, const CancellationToken&) {};
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK_EQ_INT(attempts, 1);
    CHECK(!chunks.empty() && chunks[0].kind == AgentStreamChunk::Kind::kTextString);
    CHECK(last_is_error_with(chunks, "server"));
  }

  // retry.spec: abort during retry sleep yields aborted error, no new attempt.
  {
    CancellationToken token;
    AgentStreamRequest abort_request;
    abort_request.signal = token;
    int attempts = 0;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      (void)sink(error_of("rate_limit", 429));
    };
    ProviderRetryOptions options;
    options.maxRetries = 3;
    options.sleep = [&token](std::uint64_t, const CancellationToken&) {
      token.cancel();
    };
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), abort_request);
    CHECK_EQ_INT(attempts, 1);
    CHECK(last_is_error_with(chunks, "aborted"));
  }

  // retry.spec T-17: network kind budget caps retries independently.
  {
    int attempts = 0;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      (void)sink(error_of("network"));
    };
    ProviderRetryOptions options;
    options.maxRetries = 5;
    options.unreachableMaxRetries = 1;
    options.sleep = [](std::uint64_t, const CancellationToken&) {};
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK_EQ_INT(attempts, 2);
    CHECK(last_is_error_with(chunks, "network"));
  }

  // retry.spec T-17: retryOneShot allows exactly one retry.
  {
    int attempts = 0;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      (void)sink(error_of("server", 503));
    };
    ProviderRetryOptions options;
    options.maxRetries = 5;
    options.retryOneShot = true;
    options.sleep = [](std::uint64_t, const CancellationToken&) {};
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK_EQ_INT(attempts, 2);
    CHECK(last_is_error_with(chunks, "server"));
  }

  // retry.spec T-17: timeout budget 0 means no timeout retries.
  {
    int attempts = 0;
    const AgentStreamFn stream = [&attempts](const AgentStreamRequest&,
                                             const zeta::providers::ChunkSink& sink) {
      ++attempts;
      (void)sink(error_of("timeout", 408));
    };
    ProviderRetryOptions options;
    options.maxRetries = 3;
    options.timeoutMaxRetries = 0;
    options.sleep = [](std::uint64_t, const CancellationToken&) {};
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK_EQ_INT(attempts, 1);
    CHECK(last_is_error_with(chunks, "timeout"));
  }

  // terminal.spec: EOF without terminal chunk is never retried as stop;
  // through the retry wrapper it becomes incomplete_stream/no_completion.
  {
    const AgentStreamFn stream = [](const AgentStreamRequest&,
                                    const zeta::providers::ChunkSink& sink) {
      (void)sink(AgentStreamChunk::text_string("partial"));
    };
    ProviderRetryOptions options;
    options.maxRetries = 0;
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), request);
    CHECK(last_is_error_with(chunks, "incomplete_stream"));
    if (!chunks.empty()) {
      CHECK_STREQ(chunks.back().error.message, "no_completion");
    }
  }

  // P12 cancel projection, first form: stream ends aborted without a
  // terminal chunk -> done(stopReason=aborted) with no durationMs.
  {
    CancellationToken token;
    AgentStreamRequest abort_request;
    abort_request.signal = token;
    const AgentStreamFn stream = [&token](const AgentStreamRequest&,
                                          const zeta::providers::ChunkSink& sink) {
      (void)sink(AgentStreamChunk::text_string("partial"));
      token.cancel();
    };
    ProviderRetryOptions options;
    options.maxRetries = 3;
    const auto chunks =
        collect(zeta::providers::with_provider_retry(stream, options), abort_request);
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
    if (!chunks.empty()) {
      CHECK(chunks.back().stopReason == AgentStopReason::kAborted);
      CHECK(!chunks.back().durationMs.has_value());
    }
  }

  // sleep_with_abort: pre-cancelled token throws aborted immediately.
  {
    CancellationToken token;
    token.cancel();
    bool threw_aborted = false;
    try {
      zeta::providers::sleep_with_abort(1000, token);
    } catch (const ProviderStreamException& ex) {
      threw_aborted = ex.error.code == "aborted";
    }
    CHECK(threw_aborted);
  }

  // retryDelayMs defaults: attempt0 exp=250, jitter default 0.5*100=50.
  {
    AgentStreamError plain;
    plain.code = "server";
    CHECK_EQ_INT(zeta::providers::retry_delay_ms(0, plain), 300);
    CHECK_EQ_INT(zeta::providers::retry_delay_ms(1, plain), 550);
  }

  return zp_test::finish("retry_spec");
}