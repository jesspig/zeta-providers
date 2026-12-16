#include "zeta/providers/fetch.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <mutex>

#if !defined(_WIN32)
#include <signal.h>
#endif

#include <curl/curl.h>

#include "zeta/runtime/log.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

namespace {

void ignore_sigpipe_once() {
#if !defined(_WIN32)
  static std::once_flag flag;
  std::call_once(flag, [] { ::signal(SIGPIPE, SIG_IGN); });
#endif
}

void ensure_curl_initialized() {
  static std::once_flag flag;
  std::call_once(flag, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::string lower_copy(std::string_view text) {
  std::string result(text);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return result;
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

ProviderStreamException make_fetch_failed();

bool credential_header(std::string_view name) {
  for (const auto prefix : {"authorization", "proxy-authorization", "cookie",
                            "set-cookie", "x-api-key", "x-goog-api-key",
                            "x-zeta-token", "api-key", "token", "secret", "credential"}) {
    if (name.starts_with(prefix)) return true;
  }
  return name.ends_with("auth") || name.ends_with("secret") || name.ends_with("credential");
}

bool credential_param(std::string_view encoded) {
  if (encoded.empty()) return false;
  int length = 0;
  std::unique_ptr<char, decltype(&curl_free)> decoded(
      curl_easy_unescape(nullptr, encoded.data(), static_cast<int>(encoded.size()), &length),
      curl_free);
  if (!decoded) throw make_fetch_failed();
  const auto name = lower_copy(std::string_view(decoded.get(), length));
  for (const auto key : {"key", "api_key", "apikey", "token", "access_token",
                         "refresh_token", "x-goog-api-key", "code", "sig",
                         "signature", "credential"}) {
    if (name == key) return true;
  }
  return name.ends_with("secret") || name.ends_with("credential") ||
         (name.starts_with("x-") && (name.ends_with("-key") || name.ends_with("-token")));
}

void strip_credential_query(CURLU* url) {
  char* raw = nullptr;
  const auto status = curl_url_get(url, CURLUPART_QUERY, &raw, 0);
  if (status == CURLUE_NO_QUERY) return;
  if (status != CURLUE_OK) throw make_fetch_failed();
  std::unique_ptr<char, decltype(&curl_free)> query(raw, curl_free);
  std::string_view rest(query.get());
  std::string kept;
  while (!rest.empty()) {
    const auto param = rest.substr(0, rest.find('&'));
    if (!credential_param(param.substr(0, param.find('=')))) {
      if (!kept.empty()) kept += '&';
      kept += param;
    }
    if (rest.size() == param.size()) break;
    rest.remove_prefix(param.size() + 1);
  }
  if (curl_url_set(url, CURLUPART_QUERY, kept.empty() ? nullptr : kept.c_str(), 0) != CURLUE_OK) {
    throw make_fetch_failed();
  }
}

struct Origin {
  std::string scheme, host, port;
  bool operator==(const Origin&) const = default;
};

std::string resolve_location(const std::string& base, const std::string& location,
                             bool& cross_origin) {
  std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
  if (!url) throw make_fetch_failed();
  const auto set_url = [&](const std::string& value) {
    if (curl_url_set(url.get(), CURLUPART_URL, value.c_str(), CURLU_DISALLOW_USER) != CURLUE_OK) {
      throw make_fetch_failed();
    }
  };
  const auto part = [&](CURLUPart key, unsigned flags = 0) {
    char* raw = nullptr;
    if (curl_url_get(url.get(), key, &raw, flags) != CURLUE_OK) throw make_fetch_failed();
    std::unique_ptr<char, decltype(&curl_free)> text(raw, curl_free);
    return std::string(text.get());
  };
  const auto origin = [&] {
    return Origin{lower_copy(part(CURLUPART_SCHEME)), lower_copy(part(CURLUPART_HOST)),
                  part(CURLUPART_PORT, CURLU_DEFAULT_PORT)};
  };
  set_url(base);
  const auto from = origin();
  set_url(location);
  const auto to = origin();
  if ((to.scheme != "https" && to.scheme != "http") ||
      (from.scheme == "https" && to.scheme != "https")) {
    throw make_fetch_failed();
  }
  cross_origin = from != to;
  if (cross_origin) strip_credential_query(url.get());
  return part(CURLUPART_URL);
}

bool is_redirect_status(int status) {
  return status == 300 || status == 301 || status == 302 || status == 303 ||
         status == 307 || status == 308;
}

struct HopContext {
  const CancellationToken* token = nullptr;
  const std::function<bool(const HttpResponseHead&)>* head_sink = nullptr;
  const std::function<bool(std::string_view)>* body_sink = nullptr;
  HttpResponseHead head;
  std::exception_ptr callback_error;
  bool head_done = false;
  bool redirect_hop = false;
  bool head_aborted = false;
  bool sink_stopped = false;
  bool token_aborted = false;
  char error_buffer[CURL_ERROR_SIZE]{};
};

std::size_t header_callback(char* ptr, std::size_t size, std::size_t nmemb,
                            void* userdata) noexcept try {
  const std::size_t total = size * nmemb;
  auto* ctx = static_cast<HopContext*>(userdata);
  const std::string_view line(ptr, total);
  const std::string trimmed = trim_copy(line);
  if (trimmed.empty()) {
    if (ctx->head.status >= 100 && ctx->head.status < 200) {
      ctx->head = {};
      return total;
    }
    if (!ctx->head_done) {
      ctx->head_done = true;
      const std::optional<std::string> location = ctx->head.header("location");
      ctx->redirect_hop =
          is_redirect_status(ctx->head.status) && location && !location->empty();
      if (!ctx->redirect_hop && ctx->head_sink != nullptr &&
          !(*ctx->head_sink)(ctx->head)) {
        ctx->head_aborted = true;
        return 0;
      }
    }
    return total;
  }
  if (line.rfind("HTTP/", 0) == 0) {
    const std::size_t space = line.find(32);
    if (space != std::string_view::npos) {
      int code = 0;
      for (std::size_t i = space + 1; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch < 48 || ch > 57) break;
        code = code * 10 + (ch - 48);
      }
      if (code >= 100) ctx->head.status = code;
    }
    return total;
  }
  const std::size_t colon = line.find(58);
  if (colon != std::string_view::npos) {
    ctx->head.headers.emplace_back(trim_copy(line.substr(0, colon)),
                                  trim_copy(line.substr(colon + 1)));
  }
  return total;
} catch (...) {
  static_cast<HopContext*>(userdata)->callback_error = std::current_exception();
  return 0;
}

std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb,
                           void* userdata) noexcept try {
  const std::size_t total = size * nmemb;
  auto* ctx = static_cast<HopContext*>(userdata);
  if (ctx->redirect_hop) return total;
  if (ctx->head_aborted || ctx->sink_stopped) return 0;
  if (ctx->token != nullptr && ctx->token->cancelled()) {
    ctx->token_aborted = true;
    return 0;
  }
  if (ctx->body_sink == nullptr) return total;
  if (!(*ctx->body_sink)(std::string_view(ptr, total))) {
    ctx->sink_stopped = true;
    return 0;
  }
  return total;
} catch (...) {
  static_cast<HopContext*>(userdata)->callback_error = std::current_exception();
  return 0;
}

int progress_callback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) noexcept {
  auto* ctx = static_cast<HopContext*>(userdata);
  if (ctx->token != nullptr && ctx->token->cancelled()) {
    ctx->token_aborted = true;
    return 1;
  }
  if (ctx->head_aborted || ctx->sink_stopped) return 1;
  return 0;
}

AgentStreamError egress_denied_error() {
  AgentStreamError error;
  error.code = "EGRESS_DENIED";
  error.message = "EGRESS_DENIED";
  return error;
}

ProviderStreamException make_fetch_failed() {
  AgentStreamError error;
  error.code = "unknown";
  error.message = "fetch failed";
  return ProviderStreamException(std::move(error));
}

class EgressTransport final : public FetchTransport {
 public:
  EgressTransport(std::shared_ptr<FetchTransport> inner, EgressJudge judge)
      : inner_(std::move(inner)), judge_(std::move(judge)) {}

  void perform(const FetchRequest& request,
               const std::function<bool(const HttpResponseHead&)>& head_sink,
               const std::function<bool(std::string_view)>& body_sink,
               FetchOutcome& outcome) override {
    if (judge_) {
      HookDecision decision = HookDecision::kDeny;
      try {
        decision = judge_(EgressRequest{
            request.url, "fetch",
            request.body.has_value() ? request.body->size() : std::uint64_t{0}});
      } catch (...) {
        throw ProviderStreamException(egress_denied_error());
      }
      if (decision != HookDecision::kAllow) {
        throw ProviderStreamException(egress_denied_error());
      }
    }
    inner_->perform(request, head_sink, body_sink, outcome);
  }

 private:
  std::shared_ptr<FetchTransport> inner_;
  EgressJudge judge_;
};

}  // namespace

std::optional<std::string> HttpResponseHead::header(std::string_view name) const {
  const std::string wanted = lower_copy(name);
  for (const auto& entry : headers) {
    if (lower_copy(entry.first) == wanted) return entry.second;
  }
  return std::nullopt;
}

std::shared_ptr<FetchTransport> with_egress_judge(
    std::shared_ptr<FetchTransport> inner, EgressJudge judge) {
  if (!judge) return inner;
  // A wrapper only sees the first URL. Run both policies inside the hop loop.
  if (auto curl = std::dynamic_pointer_cast<CurlFetchTransport>(inner)) {
    auto options = curl->options_;
    options.egress = [judge = std::move(judge), prior = std::move(options.egress)](
                         const EgressRequest& request) {
      if (judge(request) != HookDecision::kAllow) return HookDecision::kDeny;
      return prior ? prior(request) : HookDecision::kAllow;
    };
    return std::make_shared<CurlFetchTransport>(std::move(options));
  }
  return std::make_shared<EgressTransport>(std::move(inner), std::move(judge));
}

CurlFetchTransport::CurlFetchTransport(CurlTransportOptions options)
    : options_(std::move(options)) {}

void CurlFetchTransport::perform(
    const FetchRequest& request,
    const std::function<bool(const HttpResponseHead&)>& head_sink,
    const std::function<bool(std::string_view)>& body_sink, FetchOutcome& outcome) {
  ignore_sigpipe_once();
  ensure_curl_initialized();
  outcome = FetchOutcome{};

  std::string current_url = request.url;
  std::string current_method = request.method;
  std::optional<std::string> current_body = request.body;
  std::vector<std::pair<std::string, std::string>> current_headers = request.headers;

  constexpr int max_redirects = 5;
  for (int hop = 0; hop <= max_redirects; ++hop) {
    if (request.token && request.token->cancelled()) {
      outcome.aborted = true;
      return;
    }
    if (options_.egress) {
      HookDecision decision = HookDecision::kDeny;
      try {
        decision = options_.egress(EgressRequest{
            current_url, "fetch",
            current_body.has_value() ? current_body->size() : std::uint64_t{0}});
      } catch (...) {
        throw ProviderStreamException(egress_denied_error());
      }
      if (decision != HookDecision::kAllow) {
        throw ProviderStreamException(egress_denied_error());
      }
    }

    HopContext ctx;
    ctx.token = request.token;
    ctx.head_sink = &head_sink;
    ctx.body_sink = &body_sink;

    CURL* curl = curl_easy_init();
    if (curl == nullptr) throw make_fetch_failed();

    curl_slist* headers = nullptr;
    for (const auto& header : current_headers) {
      headers = curl_slist_append(
          headers, (header.first + ": " + header.second).c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, current_url.c_str());
    if (current_body.has_value()) {
      curl_easy_setopt(curl, CURLOPT_POSTFIELDS, current_body->c_str());
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                       static_cast<long>(current_body->size()));
    } else if (current_method != "GET") {
      curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, current_method.c_str());
    }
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
    curl_easy_setopt(curl, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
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
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (ctx.callback_error) std::rethrow_exception(ctx.callback_error);
    if (ctx.token_aborted ||
        (request.token != nullptr && request.token->cancelled())) {
      outcome.aborted = true;
      return;
    }
    if (ctx.head_aborted || ctx.sink_stopped) {
      outcome.aborted = true;
      return;
    }
    if (res != CURLE_OK) {
      if (options_.logger != nullptr) {
        using zeta::runtime::Value;
        Value::Object fields{{"native_code", Value::i64(static_cast<int>(res))}};
        options_.logger->warn("providers", "fetch transport failed",
                              Value::object(std::move(fields)));
      }
      throw make_fetch_failed();
    }

    if (!ctx.redirect_hop) return;
    if (hop >= max_redirects) throw make_fetch_failed();

    const std::string location = ctx.head.header("location").value_or("");
    bool cross_origin = false;
    const std::string next_url = resolve_location(current_url, location, cross_origin);
    const bool drop_body =
        (ctx.head.status == 301 || ctx.head.status == 302 || ctx.head.status == 303) &&
        current_method != "GET" && current_method != "HEAD";
    if (drop_body) {
      current_method = "GET";
      current_body.reset();
      std::vector<std::pair<std::string, std::string>> kept;
      for (const auto& header : current_headers) {
        const std::string name = lower_copy(header.first);
        if (name != "content-length" && name != "content-type") {
          kept.push_back(header);
        }
      }
      current_headers = std::move(kept);
    }
    if (cross_origin) {
      std::erase_if(current_headers, [](const auto& header) {
        const auto name = lower_copy(trim_copy(header.first));
        return name == "host" || credential_header(name);
      });
    }
    current_url = next_url;
  }
  throw make_fetch_failed();
}

Result<CollectedResponse> perform_collect(FetchTransport& transport,
                                          const FetchRequest& request) {
  CollectedResponse collected;
  FetchOutcome outcome;
  try {
    transport.perform(
        request,
        [&collected](const HttpResponseHead& head) {
          collected.head = head;
          return true;
        },
        [&collected](std::string_view bytes) {
          collected.body.append(bytes);
          return true;
        },
        outcome);
  } catch (const ProviderStreamException& ex) {
    return Result<CollectedResponse>(ex.error);
  }
  if (outcome.aborted) {
    AgentStreamError error;
    error.code = "aborted";
    error.message = "ABORTED";
    return Result<CollectedResponse>(std::move(error));
  }
  return Result<CollectedResponse>(std::move(collected));
}

}  // namespace zeta::providers