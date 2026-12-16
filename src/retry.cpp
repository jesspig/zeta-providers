#include "zeta/providers/retry.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace zeta::providers {

namespace {

AgentStreamError aborted_error() {
  AgentStreamError error;
  error.code = "aborted";
  error.message = "ABORTED";
  return error;
}

[[noreturn]] void throw_aborted() {
  throw ProviderStreamException(aborted_error());
}

std::string trim_copy(std::string_view text) {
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
  return std::string(text.substr(first, last - first));
}

// TS /^\d+(?:\.\d+)?$/: at least one leading digit, then an optional
// dot that must be followed by at least one more digit.
bool is_digit_string(std::string_view text) {
  if (text.empty()) return false;
  std::size_t i = 0;
  while (i < text.size() && text[i] >= 48 && text[i] <= 57) ++i;
  if (i == 0) return false;
  if (i == text.size()) return true;
  if (text[i] != 46) return false;
  ++i;
  if (i == text.size()) return false;
  while (i < text.size()) {
    if (text[i] < 48 || text[i] > 57) return false;
    ++i;
  }
  return true;
}

int month_from_name(std::string_view text) {
  if (text.size() < 3) return 0;
  std::string name;
  for (std::size_t i = 0; i < 3; ++i) {
    name.push_back(static_cast<char>(std::tolower(
        static_cast<unsigned char>(text[i]))));
  }
  static const char* kMonths[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                  "jul", "aug", "sep", "oct", "nov", "dec"};
  for (int i = 0; i < 12; ++i) {
    if (name == kMonths[i]) return i + 1;
  }
  return 0;
}

long long days_from_civil(long long year, long long month, long long day) {
  year -= month <= 2 ? 1 : 0;
  const long long era = (year >= 0 ? year : year - 399) / 400;
  const long long yoe = year - era * 400;
  const long long mp = month > 2 ? month - 3 : month + 9;
  const long long doy = (153 * mp + 2) / 5 + day - 1;
  const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

bool read_int(std::string_view text, std::size_t* pos, int max_digits,
              long long* out) {
  std::size_t i = *pos;
  long long value = 0;
  int count = 0;
  while (i < text.size() && text[i] >= 48 && text[i] <= 57 &&
         count < max_digits) {
    value = value * 10 + (text[i] - 48);
    ++i;
    ++count;
  }
  if (count == 0) return false;
  *pos = i;
  *out = value;
  return true;
}

bool read_time(std::string_view text, std::size_t* pos, long long* hour,
               long long* minute, long long* second) {
  if (!read_int(text, pos, 2, hour)) return false;
  if (*pos >= text.size() || text[*pos] != 58) return false;
  ++(*pos);
  if (!read_int(text, pos, 2, minute)) return false;
  if (*pos >= text.size() || text[*pos] != 58) return false;
  ++(*pos);
  return read_int(text, pos, 2, second);
}

bool skip_spaces(std::string_view text, std::size_t* pos) {
  bool skipped = false;
  while (*pos < text.size() && text[*pos] == 32) { ++(*pos); skipped = true; }
  return skipped;
}

std::optional<double> parse_http_date_ms(std::string_view text) {
  long long year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  const std::size_t comma = text.find(44);
  if (comma != std::string_view::npos) {
    std::size_t pos = comma + 1;
    if (!skip_spaces(text, &pos)) return std::nullopt;
    if (!read_int(text, &pos, 2, &day)) return std::nullopt;
    if (pos < text.size() && text[pos] == 45) {
      ++pos;
      month = month_from_name(text.substr(pos, 3));
      if (month == 0 || pos + 3 > text.size()) return std::nullopt;
      pos += 3;
      if (pos >= text.size() || text[pos] != 45) return std::nullopt;
      ++pos;
      long long short_year = 0;
      if (!read_int(text, &pos, 2, &short_year)) return std::nullopt;
      year = short_year < 50 ? 2000 + short_year : 1900 + short_year;
    } else {
      if (!skip_spaces(text, &pos)) return std::nullopt;
      month = month_from_name(text.substr(pos, 3));
      if (month == 0 || pos + 3 > text.size()) return std::nullopt;
      pos += 3;
      if (!skip_spaces(text, &pos)) return std::nullopt;
      if (!read_int(text, &pos, 4, &year)) return std::nullopt;
    }
    if (!skip_spaces(text, &pos)) return std::nullopt;
    if (!read_time(text, &pos, &hour, &minute, &second)) return std::nullopt;
  } else {
    std::size_t pos = 0;
    month = month_from_name(text.substr(pos, 3));
    if (month == 0 || pos + 3 > text.size()) return std::nullopt;
    pos += 3;
    if (!skip_spaces(text, &pos)) return std::nullopt;
    if (!read_int(text, &pos, 2, &day)) return std::nullopt;
    if (!skip_spaces(text, &pos)) return std::nullopt;
    if (!read_time(text, &pos, &hour, &minute, &second)) return std::nullopt;
    if (!skip_spaces(text, &pos)) return std::nullopt;
    if (!read_int(text, &pos, 4, &year)) return std::nullopt;
  }
  if (day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) {
    return std::nullopt;
  }
  const long long days = days_from_civil(year, month, day);
  const long long seconds_total = days * 86400 + hour * 3600 + minute * 60 + second;
  return static_cast<double>(seconds_total) * 1000.0;
}

}  // namespace

std::optional<double> parse_retry_after_number(double seconds) {
  if (!std::isfinite(seconds) || seconds < 0) return std::nullopt;
  return seconds * 1000.0;
}

std::optional<double> parse_retry_after(std::optional<std::string> value,
                                        double now_ms) {
  if (!value.has_value()) return std::nullopt;
  const std::string trimmed = trim_copy(*value);
  if (trimmed.empty()) return std::nullopt;
  if (is_digit_string(trimmed)) {
    try {
      return std::stod(trimmed) * 1000.0;
    } catch (...) {
      return std::nullopt;
    }
  }
  const std::optional<double> date_ms = parse_http_date_ms(trimmed);
  if (!date_ms.has_value()) return std::nullopt;
  return std::max(0.0, *date_ms - now_ms);
}

std::uint64_t retry_delay_ms(int attempt, const AgentStreamError& error,
                             const ProviderRetryOptions& options) {
  const double initial = static_cast<double>(options.initialDelayMs.value_or(250));
  const double maximum = static_cast<double>(options.maxBackoffMs.value_or(30000));
  const double exponential =
      std::min(maximum, initial * std::pow(2.0, std::max(0, attempt)));
  const double unit = options.random ? options.random() : 0.5;
  const double jitter = unit * std::min(100.0, exponential);
  const double raw = error.retryAfterMs.has_value()
                         ? *error.retryAfterMs
                         : exponential + jitter;
  const double clamped =
      std::min({maximum, static_cast<double>(kMaxRetryDelayMs), std::max(0.0, raw)});
  return static_cast<std::uint64_t>(clamped);
}

void sleep_with_abort(std::uint64_t delay_ms, const CancellationToken& token) {
  if (token.cancelled()) throw_aborted();
  if (delay_ms == 0) return;
  if (!token.wait_for(std::chrono::milliseconds(delay_ms))) throw_aborted();
}

AgentStreamFn with_provider_retry(AgentStreamFn stream_fn,
                                  ProviderRetryOptions options) {
  const int max_retries = std::max(0, options.maxRetries.value_or(3));
  return [stream_fn, options, max_retries](const AgentStreamRequest& request,
                                           const ChunkSink& sink) mutable {
    const auto is_aborted = [&request] { return request.signal.cancelled(); };
    std::map<std::string, int> kind_counts;
    bool one_shot_spent = false;
    const auto sleep_fn = [options, &request](std::uint64_t delay_ms,
                                              const CancellationToken& tok) {
      if (options.sleep) {
        options.sleep(delay_ms, tok);
      } else {
        sleep_with_abort(delay_ms, tok);
      }
      (void)request;
    };
    for (int attempt = 0; attempt <= max_retries; ++attempt) {
      bool emitted = false;
      bool terminal = false;
      bool downstream_stop = false;
      try {
        if (is_aborted()) throw_aborted();
        stream_fn(request, [&](const AgentStreamChunk& chunk) -> bool {
          if (is_aborted()) throw_aborted();
          if (chunk.kind == AgentStreamChunk::Kind::kError) {
            throw ProviderStreamException(chunk.error);
          }
          if (chunk.kind == AgentStreamChunk::Kind::kDone) {
            terminal = true;
            const bool cont = sink(chunk);
            if (!cont) downstream_stop = true;
            return false;
          }
          if (chunk.emitted()) emitted = true;
          const bool cont = sink(chunk);
          if (!cont) downstream_stop = true;
          return cont;
        });
        if (downstream_stop) return;
        if (!terminal) {
          if (is_aborted()) {
            (void)sink(AgentStreamChunk::done(AgentStopReason::kAborted));
          } else {
            AgentStreamError error;
            error.code = "incomplete_stream";
            error.message = "no_completion";
            error.provider = request.provider;
            (void)sink(AgentStreamChunk::error_chunk(std::move(error)));
          }
          return;
        }
        return;
      } catch (const ProviderStreamException& ex) {
        const ClassifiedProviderError classified =
            classify_provider_error(ex.error);
        const AgentStreamError error =
            is_aborted() ? aborted_error() : classified.error;
        const bool give_up = is_aborted() || error.code == "aborted" ||
                             emitted || !classified.retryable ||
                             attempt >= max_retries;
        if (give_up) {
          (void)sink(AgentStreamChunk::error_chunk(error));
          return;
        }
        bool budget_exhausted = false;
        if (options.retryOneShot) {
          if (one_shot_spent) {
            budget_exhausted = true;
          } else {
            one_shot_spent = true;
          }
        } else {
          std::optional<std::uint64_t> budget;
          if (classified.kind == ProviderErrorKind::kNetwork) {
            budget = options.unreachableMaxRetries;
          } else if (classified.kind == ProviderErrorKind::kTimeout) {
            budget = options.timeoutMaxRetries;
          }
          const std::string kind_name = provider_error_kind_name(classified.kind);
          const int used = kind_counts[kind_name];
          if (budget.has_value() &&
              static_cast<std::uint64_t>(used) >= *budget) {
            budget_exhausted = true;
          } else {
            kind_counts[kind_name] = used + 1;
          }
        }
        if (budget_exhausted) {
          (void)sink(AgentStreamChunk::error_chunk(error));
          return;
        }
        try {
          sleep_fn(retry_delay_ms(attempt, error, options), request.signal);
        } catch (...) {
          (void)sink(AgentStreamChunk::error_chunk(aborted_error()));
          return;
        }
      } catch (const std::exception& ex) {
        const ClassifiedProviderError classified =
            classify_provider_error_from_message(ex.what());
        const AgentStreamError error =
            is_aborted() ? aborted_error() : classified.error;
        const bool give_up = is_aborted() || error.code == "aborted" ||
                             emitted || !classified.retryable ||
                             attempt >= max_retries;
        if (give_up) {
          (void)sink(AgentStreamChunk::error_chunk(error));
          return;
        }
        try {
          sleep_fn(retry_delay_ms(attempt, error, options), request.signal);
        } catch (...) {
          (void)sink(AgentStreamChunk::error_chunk(aborted_error()));
          return;
        }
      } catch (...) {
        const ClassifiedProviderError classified =
            classify_provider_error_from_message("unknown");
        const AgentStreamError error =
            is_aborted() ? aborted_error() : classified.error;
        (void)sink(AgentStreamChunk::error_chunk(error));
        return;
      }
    }
  };
}

}  // namespace zeta::providers