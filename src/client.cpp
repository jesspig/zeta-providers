#include "zeta/providers/client.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <random>

#if !defined(_WIN32)
#include <signal.h>
#endif

#include <curl/curl.h>

#include "normalize.hpp"
#include "sse_parser.hpp"
#include "zeta/runtime/json.hpp"
#include "zeta/runtime/log.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

struct CancellationToken::State {
  std::atomic<bool> cancelled{false};
  std::mutex mutex;
  std::condition_variable wake;
};

CancellationToken::CancellationToken() : state_(std::make_shared<State>()) {}
CancellationToken::~CancellationToken() = default;
CancellationToken::CancellationToken(const CancellationToken&) = default;
CancellationToken& CancellationToken::operator=(const CancellationToken&) = default;
CancellationToken::CancellationToken(CancellationToken&&) noexcept = default;
CancellationToken& CancellationToken::operator=(CancellationToken&&) noexcept = default;

void CancellationToken::cancel() noexcept {
  if (!state_) return;
  state_->cancelled.store(true);
  {
    const std::lock_guard<std::mutex> lock(state_->mutex);
  }
  state_->wake.notify_all();
}

bool CancellationToken::cancelled() const noexcept {
  return state_ && state_->cancelled.load();
}

bool CancellationToken::wait_for(std::chrono::milliseconds duration) const {
  if (!state_) return false;
  if (state_->cancelled.load()) return false;
  std::unique_lock<std::mutex> lock(state_->mutex);
  return !state_->wake.wait_for(lock, duration,
                                [this] { return state_->cancelled.load(); });
}

SecretString::SecretString(std::string value) : data_(std::move(value)) {}

SecretString::SecretString(SecretString&& other) noexcept
    : data_(std::move(other.data_)) {
  other.data_.clear();
}

SecretString& SecretString::operator=(SecretString&& other) noexcept {
  if (this != &other) {
    wipe();
    data_ = std::move(other.data_);
    other.data_.clear();
  }
  return *this;
}

SecretString::~SecretString() { wipe(); }

void SecretString::wipe() noexcept {
  std::fill(data_.begin(), data_.end(), '\0');
  data_.clear();
}

ProviderClient::ProviderClient(ClientOptions options)
    : options_(std::move(options)) {}

bool ProviderClient::has_registered_idempotency_key(std::string_view key) const {
  const std::lock_guard<std::mutex> lock(registry_mutex_);
  return idempotency_registry_.count(std::string(key)) != 0;
}

std::size_t ProviderClient::registered_idempotency_key_count() const {
  const std::lock_guard<std::mutex> lock(registry_mutex_);
  return idempotency_registry_.size();
}

std::string ProviderClient::generate_idempotency_key() const {
  const std::uint64_t counter = key_counter_.fetch_add(1) + 1;
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "zp-%llu-%llx",
                static_cast<unsigned long long>(counter),
                static_cast<unsigned long long>(rng()));
  return std::string(buffer);
}

namespace {

// Ignore SIGPIPE process-wide exactly once (zeta-process paradigm).
// CURLOPT_NOSIGNAL is also set per transfer below, which keeps curl
// itself from raising/handling the signal for timeouts; this
// ignore complements it: any socket write from this
// process after the peer closed must surface as a transport error
// (handled by the retry classification), never terminate the host
// application. No-op on Windows (Winsock has no SIGPIPE).
void ignore_sigpipe_once() {
#if !defined(_WIN32)
  static std::once_flag flag;
  std::call_once(flag, [] { ::signal(SIGPIPE, SIG_IGN); });
#endif
}

struct TransferContext {
  const CancellationToken* token = nullptr;
  const EventCallback* callback = nullptr;
  EventNormalizer* normalizer = nullptr;
  SseParser* parser = nullptr;
  std::uint64_t* events_delivered = nullptr;
  bool aborted_by_token = false;
  bool callback_threw = false;
  NormalizeStatus payload_status = NormalizeStatus::kOk;
  int http_status = 0;
  std::optional<std::uint64_t> retry_after_ms;
  char error_buffer[CURL_ERROR_SIZE]{};
};

bool deliver_event(TransferContext* ctx, const StreamEvent& event) {
  if (ctx->token->cancelled()) {
    ctx->aborted_by_token = true;
    return false;
  }
  ++(*ctx->events_delivered);
  if (ctx->callback != nullptr && *ctx->callback) {
    try {
      (*ctx->callback)(event);
    } catch (...) {
      ctx->callback_threw = true;
      return false;
    }
  }
  if (ctx->token->cancelled()) {
    ctx->aborted_by_token = true;
    return false;
  }
  return true;
}

std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb,
                           void* userdata) {
  const std::size_t total = size * nmemb;
  auto* ctx = static_cast<TransferContext*>(userdata);
  if (ctx->callback_threw || ctx->aborted_by_token ||
      ctx->payload_status == NormalizeStatus::kInvalidPayload ||
      ctx->payload_status == NormalizeStatus::kProviderError) {
    return 0;
  }
  if (ctx->token->cancelled()) {
    ctx->aborted_by_token = true;
    return 0;
  }
  if (ctx->http_status >= 300) {
    return total;  // drain and discard error bodies
  }
  const bool fed = ctx->parser->feed(
      std::string_view(ptr, total), [ctx](const SseFrame& frame) {
        const NormalizeStatus status = ctx->normalizer->consume(
            frame, [ctx](const StreamEvent& event) {
              return deliver_event(ctx, event);
            });
        if (status == NormalizeStatus::kInvalidPayload ||
            status == NormalizeStatus::kProviderError) {
          ctx->payload_status = status;
          return false;
        }
        return status != NormalizeStatus::kAborted;
      });
  if (ctx->parser->error()) {
    ctx->payload_status = NormalizeStatus::kInvalidPayload;
    return 0;
  }
  if (!fed) return 0;
  if (ctx->token->cancelled()) {
    ctx->aborted_by_token = true;
    return 0;
  }
  return total;
}

bool starts_with_ci(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
    const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(prefix[i])));
    if (a != b) return false;
  }
  return true;
}

std::string_view trim_view(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                           text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  return text;
}

std::size_t header_callback(char* ptr, std::size_t size, std::size_t nmemb,
                            void* userdata) {
  const std::size_t total = size * nmemb;
  auto* ctx = static_cast<TransferContext*>(userdata);
  const std::string_view line(ptr, total);
  if (line.rfind("HTTP/", 0) == 0) {
    const std::size_t space = line.find(' ');
    if (space != std::string_view::npos) {
      int code = 0;
      bool digits = true;
      for (std::size_t i = space + 1; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch < '0' || ch > '9') break;
        code = code * 10 + (ch - '0');
      }
      (void)digits;
      if (code >= 200) ctx->http_status = code;
    }
    return total;
  }
  if (starts_with_ci(line, "retry-after:")) {
    const std::string_view value =
        trim_view(line.substr(std::string_view("retry-after:").size()));
    std::uint64_t seconds = 0;
    bool any = false;
    bool valid = true;
    for (const char ch : value) {
      if (ch < '0' || ch > '9') { valid = false; break; }
      any = true;
      if (seconds < 1000000000ULL) seconds = seconds * 10ULL + static_cast<std::uint64_t>(ch - '0');
    }
    if (valid && any) ctx->retry_after_ms = seconds * 1000ULL;
  }
  return total;
}

int progress_callback(void* userdata, curl_off_t /*dltotal*/,
                      curl_off_t /*dltot*/, curl_off_t /*ultotal*/,
                      curl_off_t /*ultot*/) {
  auto* ctx = static_cast<TransferContext*>(userdata);
  if (ctx->token->cancelled()) {
    ctx->aborted_by_token = true;
    return 1;
  }
  return 0;
}

bool is_retryable_transport(CURLcode code) {
  switch (code) {
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_CONNECT:
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR:
    case CURLE_GOT_NOTHING:
    case CURLE_PARTIAL_FILE:
    case CURLE_OPERATION_TIMEDOUT:
      return true;
    default:
      return false;
  }
}

std::string endpoint_url_for(const std::string& base_url) {
  std::string base = base_url;
  while (!base.empty() && base.back() == '/') base.pop_back();
  return base + "/v1/chat/completions";
}

}  // namespace

Result<std::string> build_request_body(const ChatRequest& request) {
  using zeta::runtime::Value;
  Value::Array messages;
  for (const auto& message : request.messages) {
    Value::Object entry{{"role", Value::string(role_name(message.role))},
                          {"content", Value::string(message.content)}};
    if (!message.name.empty()) {
      entry.emplace_back("name", Value::string(message.name));
    }
    messages.push_back(Value::object(std::move(entry)));
  }
  Value::Object root{{"model", Value::string(request.model)},
                     {"messages", Value::array(std::move(messages))},
                     {"stream", Value::boolean(true)}};
  if (request.temperature.has_value()) {
    root.emplace_back("temperature", Value::f64(*request.temperature));
  }
  if (request.max_tokens.has_value()) {
    root.emplace_back("max_tokens", Value::i64(*request.max_tokens));
  }
  const auto serialized = zeta::runtime::serialize_json(Value::object(std::move(root)));
  if (!serialized.ok()) {
    return Result<std::string>(make_error(ErrorCode::kInvalidArgument));
  }
  return Result<std::string>(std::move(*serialized.text));
}

Result<CompletionInfo> ProviderClient::stream_chat(
    const ChatRequest& request, const CancellationToken& token,
    const EventCallback& on_event) const {
  ignore_sigpipe_once();
  static std::once_flag curl_once;
  std::call_once(curl_once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

  const auto log_event = [this](zeta::runtime::LogLevel level,
                                const char* message, const Error& error,
                                int attempts, int http_status) {
    if (options_.logger == nullptr) return;
    using zeta::runtime::Value;
    Value::Object fields{{"attempts", Value::i64(attempts)},
                           {"http_status", Value::i64(http_status)},
                           {"error", Value::string(error_code_name(error.code))}};
    options_.logger->emit(level, "providers", message,
                          Value::object(std::move(fields)));
  };

  if (request.model.empty() || request.messages.empty() ||
      options_.base_url.empty() || !retry_policy_valid(options_.retry)) {
    const Error error = make_error(ErrorCode::kInvalidArgument);
    log_event(zeta::runtime::LogLevel::Warn, "request rejected", error, 0, 0);
    return Result<CompletionInfo>(error);
  }
  if (token.cancelled()) {
    return Result<CompletionInfo>(make_error(ErrorCode::kCancelled));
  }

  const auto body_result = build_request_body(request);
  if (!body_result.ok()) return Result<CompletionInfo>(body_result.error());
  const std::string body = body_result.value();
  const std::string endpoint = endpoint_url_for(options_.base_url);

  if (options_.hooks.egress) {
    HookDecision decision = HookDecision::kDeny;
    try {
      decision = options_.hooks.egress(
          EgressRequest{endpoint, "chat_completion", body.size()});
    } catch (...) {
      const Error error = make_error(ErrorCode::kHookFailed);
      log_event(zeta::runtime::LogLevel::Warn, "egress hook failed", error, 0, 0);
      return Result<CompletionInfo>(error);
    }
    if (decision != HookDecision::kAllow) {
      const Error error = make_error(ErrorCode::kEgressDenied);
      log_event(zeta::runtime::LogLevel::Warn, "egress denied", error, 0, 0);
      return Result<CompletionInfo>(error);
    }
  }

  std::optional<SecretString> credential;
  if (options_.hooks.credential) {
    try {
      credential = options_.hooks.credential(
          CredentialRequest{options_.provider_id, request.model});
    } catch (...) {
      const Error error = make_error(ErrorCode::kHookFailed);
      log_event(zeta::runtime::LogLevel::Warn, "credential hook failed", error, 0, 0);
      return Result<CompletionInfo>(error);
    }
    if (!credential.has_value() || credential->empty()) {
      const Error error = make_error(ErrorCode::kCredentialUnavailable);
      log_event(zeta::runtime::LogLevel::Warn, "credential unavailable", error, 0, 0);
      return Result<CompletionInfo>(error);
    }
  } else if (options_.require_credential) {
    const Error error = make_error(ErrorCode::kCredentialUnavailable);
    log_event(zeta::runtime::LogLevel::Warn, "credential unavailable", error, 0, 0);
    return Result<CompletionInfo>(error);
  }

  const std::string idempotency_key = !request.idempotency_key.empty()
                                          ? request.idempotency_key
                                          : generate_idempotency_key();
  {
    const std::lock_guard<std::mutex> lock(registry_mutex_);
    idempotency_registry_.insert(idempotency_key);
  }

  EventNormalizer normalizer;
  std::uint64_t events_delivered = 0;
  int attempts = 0;

  const auto sleep_before_retry =
      [this, &token](std::uint64_t delay_ms) -> std::optional<Error> {
    bool slept = false;
    try {
      if (options_.sleeper) {
        slept = options_.sleeper(delay_ms, token);
      } else {
        slept = token.wait_for(std::chrono::milliseconds(delay_ms));
      }
    } catch (...) {
      return make_error(ErrorCode::kHookFailed, 0, 0, 0);
    }
    if (!slept) return make_error(ErrorCode::kCancelled, 0, 0, 0);
    return std::nullopt;
  };

  for (int attempt = 1; attempt <= options_.retry.max_attempts; ++attempt) {
    if (token.cancelled()) {
      return Result<CompletionInfo>(
          make_error(ErrorCode::kCancelled, 0, 0, attempts));
    }
    ++attempts;
    SseParser parser;
    TransferContext ctx;
    ctx.token = &token;
    ctx.callback = &on_event;
    ctx.normalizer = &normalizer;
    ctx.parser = &parser;
    ctx.events_delivered = &events_delivered;

    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
      return Result<CompletionInfo>(
          make_error(ErrorCode::kTransport, 0, 0, attempts));
    }

    curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Accept: text/event-stream");
    headers = curl_slist_append(
        headers, ("Idempotency-Key: " + idempotency_key).c_str());
    if (normalizer.watermark().has_value()) {
      headers = curl_slist_append(
          headers,
          ("Last-Event-ID: " + std::to_string(*normalizer.watermark())).c_str());
    }
    std::string authorization;
    if (credential.has_value()) {
      authorization = "Authorization: Bearer ";
      authorization.append(credential->view());
      headers = curl_slist_append(headers, authorization.c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, endpoint.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &header_callback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progress_callback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, ctx.error_buffer);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(options_.connect_timeout_ms));
    if (options_.transfer_timeout_ms > 0) {
      curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                       static_cast<long>(options_.transfer_timeout_ms));
    }
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER,
                     options_.tls.verify_peer ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST,
                     options_.tls.verify_peer ? 2L : 0L);
    std::string ca_storage;
    curl_blob ca_blob{};
    if (options_.tls.verify_peer) {
      const std::string_view ca_source = !options_.tls.ca_pem.empty()
                                             ? std::string_view(options_.tls.ca_pem)
                                             : embedded_ca_pem();
      if (!ca_source.empty()) {
        ca_storage.assign(ca_source);
        ca_blob.data = ca_storage.data();
        ca_blob.len = ca_storage.size();
        ca_blob.flags = CURL_BLOB_COPY;
        curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &ca_blob);
      }
    }

    const CURLcode res = curl_easy_perform(curl);
    long info_status = 0;
    if (res == CURLE_OK) {
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &info_status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    const int http_status = ctx.http_status != 0
                              ? ctx.http_status
                              : static_cast<int>(info_status);

    if (ctx.callback_threw) {
      const Error error = make_error(ErrorCode::kHookFailed, 0, 0, attempts);
      log_event(zeta::runtime::LogLevel::Warn, "event callback failed", error,
                attempts, http_status);
      return Result<CompletionInfo>(error);
    }
    if (token.cancelled() || ctx.aborted_by_token) {
      return Result<CompletionInfo>(
          make_error(ErrorCode::kCancelled, 0, 0, attempts));
    }
    if (ctx.payload_status == NormalizeStatus::kInvalidPayload) {
      const Error error =
          make_error(ErrorCode::kInvalidPayload, http_status, 0, attempts);
      log_event(zeta::runtime::LogLevel::Error, "invalid payload", error,
                attempts, http_status);
      return Result<CompletionInfo>(error);
    }
    if (ctx.payload_status == NormalizeStatus::kProviderError) {
      const Error error =
          make_error(ErrorCode::kProviderError, http_status, 0, attempts);
      log_event(zeta::runtime::LogLevel::Error, "provider error", error, attempts,
                http_status);
      return Result<CompletionInfo>(error);
    }

    if (res != CURLE_OK) {
      const bool tls_failure =
          res == CURLE_PEER_FAILED_VERIFICATION ||
          (res == CURLE_SSL_CONNECT_ERROR && options_.tls.verify_peer);
      if (tls_failure) {
        const Error error =
            make_error(ErrorCode::kTlsVerifyFailed, 0, static_cast<int>(res), attempts);
        log_event(zeta::runtime::LogLevel::Error, "tls verification failed",
                  error, attempts, http_status);
        return Result<CompletionInfo>(error);
      }
      if (res == CURLE_ABORTED_BY_CALLBACK) {
        return Result<CompletionInfo>(
            make_error(ErrorCode::kCancelled, 0, static_cast<int>(res), attempts));
      }
      if (is_retryable_transport(res) && attempt < options_.retry.max_attempts) {
        const std::uint64_t delay = compute_retry_delay_ms(
            options_.retry, attempt, std::nullopt);
        if (const auto sleep_error = sleep_before_retry(delay)) {
          Error error = *sleep_error;
          error.attempts = attempts;
          return Result<CompletionInfo>(error);
        }
        continue;
      }
      const Error error =
          make_error(ErrorCode::kTransport, 0, static_cast<int>(res), attempts);
      log_event(zeta::runtime::LogLevel::Error, "transport failure", error,
                attempts, http_status);
      return Result<CompletionInfo>(error);
    }

    if (http_status >= 200 && http_status < 300) {
      parser.finish();
      if (normalizer.done() || normalizer.finished()) {
        CompletionInfo info;
        info.message_id = normalizer.message_id();
        info.model = normalizer.model().empty() ? request.model : normalizer.model();
        info.text = normalizer.text();
        info.finish_reason = normalizer.finish_reason();
        info.usage = normalizer.usage();
        info.attempts = attempts;
        info.events_delivered = events_delivered;
        info.idempotency_key = idempotency_key;
        log_event(zeta::runtime::LogLevel::Info, "stream completed",
                  Error{}, attempts, http_status);
        return Result<CompletionInfo>(std::move(info));
      }
      if (attempt < options_.retry.max_attempts) {
        const std::uint64_t delay = compute_retry_delay_ms(
            options_.retry, attempt, std::nullopt);
        if (const auto sleep_error = sleep_before_retry(delay)) {
          Error error = *sleep_error;
          error.attempts = attempts;
          return Result<CompletionInfo>(error);
        }
        continue;
      }
      const Error error = make_error(ErrorCode::kStreamInterrupted, http_status, 0,
                                     attempts);
      log_event(zeta::runtime::LogLevel::Error, "stream interrupted", error,
                attempts, http_status);
      return Result<CompletionInfo>(error);
    }

    const bool retryable_http = http_status == 429 || http_status == 408 ||
                                http_status == 500 || http_status == 502 ||
                                http_status == 503 || http_status == 504;
    if (retryable_http && attempt < options_.retry.max_attempts) {
      const std::uint64_t delay = compute_retry_delay_ms(
          options_.retry, attempt, ctx.retry_after_ms);
      if (const auto sleep_error = sleep_before_retry(delay)) {
        Error error = *sleep_error;
        error.attempts = attempts;
        return Result<CompletionInfo>(error);
      }
      continue;
    }
    const Error error =
        make_error(ErrorCode::kHttpStatus, http_status, 0, attempts);
    log_event(zeta::runtime::LogLevel::Warn, "provider http status", error,
              attempts, http_status);
    return Result<CompletionInfo>(error);
  }

  return Result<CompletionInfo>(
      make_error(ErrorCode::kTransport, 0, 0, attempts));
}

Result<CompletionInfo> ProviderClient::stream_chat(
    const ChatRequest& request, const EventCallback& on_event) const {
  return stream_chat(request, CancellationToken{}, on_event);
}

Result<CompletionInfo> ProviderClient::chat(const ChatRequest& request) const {
  return stream_chat(request, CancellationToken{}, EventCallback{});
}

}  // namespace zeta::providers
