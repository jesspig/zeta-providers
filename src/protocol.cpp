#include "zeta/providers/protocol.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cmath>

#include "js_value.hpp"
#include "zeta/providers/retry.hpp"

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
  std::fill(data_.begin(), data_.end(), char(0));
  data_.clear();
}

const char* role_name(Role role) noexcept {
  switch (role) {
    case Role::kSystem: return "system";
    case Role::kUser: return "user";
    case Role::kAssistant: return "assistant";
    case Role::kToolResult: return "toolResult";
  }
  return "user";
}

std::optional<Role> role_from_name(std::string_view name) {
  if (name == "system") return Role::kSystem;
  if (name == "user") return Role::kUser;
  if (name == "assistant") return Role::kAssistant;
  if (name == "toolResult") return Role::kToolResult;
  return std::nullopt;
}

const char* agent_stop_reason_name(AgentStopReason reason) noexcept {
  switch (reason) {
    case AgentStopReason::kStop: return "stop";
    case AgentStopReason::kLength: return "length";
    case AgentStopReason::kError: return "error";
    case AgentStopReason::kAborted: return "aborted";
  }
  return "stop";
}

double now_millis() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration<double, std::milli>(now).count();
}

namespace {

std::optional<double> numeric_field(const zeta::runtime::Value& record,
                                    std::initializer_list<const char*> keys) {
  for (const char* key : keys) {
    const zeta::runtime::Value* value = record.find(key);
    if (value == nullptr) continue;
    std::optional<double> number;
    if (const auto u = value->as_u64()) {
      number = static_cast<double>(*u);
    } else if (const auto i = value->as_i64()) {
      number = static_cast<double>(*i);
    } else if (const auto f = value->as_f64()) {
      number = *f;
    }
    if (number.has_value() && std::isfinite(*number)) return number;
  }
  return std::nullopt;
}

std::optional<AgentUsage> normalize_usage_value(const zeta::runtime::Value& value) {
  if (!value.is_object()) return std::nullopt;
  const auto input = numeric_field(
      value, {"input_tokens", "inputTokens", "prompt_tokens", "promptTokenCount"});
  const auto output = numeric_field(
      value, {"output_tokens", "outputTokens", "completion_tokens",
              "candidatesTokenCount"});
  std::optional<double> total = numeric_field(
      value, {"total_tokens", "totalTokens", "totalTokenCount"});
  if (!total.has_value() && (input.has_value() || output.has_value())) {
    total = input.value_or(0.0) + output.value_or(0.0);
  }
  if (!input.has_value() && !output.has_value() && !total.has_value()) {
    return std::nullopt;
  }
  AgentUsage usage;
  usage.inputTokens = input;
  usage.outputTokens = output;
  usage.totalTokens = total;
  return usage;
}

std::string upper_copy(const std::string& text) {
  std::string result(text);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::toupper(ch));
                 });
  return result;
}

}  // namespace

AgentStreamChunk done_chunk(AgentStopReason stop_reason,
                            const zeta::runtime::Value& usage_value,
                            const std::optional<std::string>& response_id,
                            double started_at_ms) {
  AgentStreamChunk chunk = AgentStreamChunk::done(stop_reason);
  chunk.usage = normalize_usage_value(usage_value);
  chunk.durationMs = std::max(0.0, now_millis() - started_at_ms);
  chunk.responseId = response_id;
  return chunk;
}

AgentStreamChunk make_error_chunk(AgentStreamError error) {
  return AgentStreamChunk::error_chunk(std::move(error));
}

AgentStreamChunk incomplete_stream_chunk(
    const std::string& provider, const std::optional<std::string>& response_id,
    std::optional<double> started_at_ms) {
  AgentStreamError error;
  error.code = "incomplete_stream";
  error.message = "no_completion";
  error.provider = provider;
  error.responseId = response_id;
  if (started_at_ms.has_value()) {
    error.durationMs = std::max(0.0, now_millis() - *started_at_ms);
  }
  return AgentStreamChunk::error_chunk(std::move(error));
}

AgentStreamError http_error(const std::string& provider, int status,
                            const std::optional<std::string>& retry_after) {
  AgentStreamError error;
  if (status == 429) {
    error.code = "rate_limit";
  } else if (status >= 500) {
    error.code = "server";
  } else if (status == 401 || status == 403) {
    error.code = "auth";
  } else if (status >= 400 && status < 500) {
    error.code = "invalid_request";
  } else {
    error.code = "http_error";
  }
  error.message = upper_copy(provider) + "_HTTP_" + std::to_string(status);
  error.status = status;
  error.provider = provider;
  error.retryAfterMs = parse_retry_after(retry_after, now_millis());
  return error;
}

zeta::runtime::Value to_tool_parameters(const AgentToolSchema& schema) {
  using zeta::runtime::Value;
  if (schema.inputSchema.has_value() && detail::js_object_like(*schema.inputSchema)) {
    return *schema.inputSchema;
  }
  Value::Object properties;
  std::vector<std::string> required;
  for (const auto& parameter : schema.parameters) {
    Value::Object entry;
    entry.emplace_back("type", Value::string(parameter.type));
    entry.emplace_back("description", Value::string(parameter.description));
    properties.emplace_back(parameter.name, Value::object(std::move(entry)));
    if (parameter.required.value_or(false)) required.push_back(parameter.name);
  }
  Value::Object root;
  root.emplace_back("type", Value::string("object"));
  root.emplace_back("properties", Value::object(std::move(properties)));
  if (!required.empty()) {
    Value::Array required_values;
    for (auto& name : required) required_values.push_back(Value::string(std::move(name)));
    root.emplace_back("required", Value::array(std::move(required_values)));
  }
  root.emplace_back("additionalProperties", Value::boolean(false));
  return Value::object(std::move(root));
}

}  // namespace zeta::providers