#pragma once

// Stream protocol types translated from the TS facade surface:
// AgentMessage / AgentStreamChunk / AgentStreamRequest /
// AgentStreamFn, AgentStopReason (four states), AgentUsage.
// Content is a runtime Value (TS `unknown`); adapters apply the
// TS typeof/stringify/String() rules to it explicitly.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "zeta/providers/error.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

// Copyable cancellation handle (TS AbortSignal analogue): copies
// share one state. cancel() is idempotent and wakes waiters.
class CancellationToken {
 public:
  CancellationToken();
  ~CancellationToken();
  CancellationToken(const CancellationToken&);
  CancellationToken& operator=(const CancellationToken&);
  CancellationToken(CancellationToken&&) noexcept;
  CancellationToken& operator=(CancellationToken&&) noexcept;

  void cancel() noexcept;
  [[nodiscard]] bool cancelled() const noexcept;

  // Waits up to `duration`; returns true when the full duration
  // elapsed, false when cancellation interrupted the wait.
  bool wait_for(std::chrono::milliseconds duration) const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

// Move-only secret byte material; wiped before release.
class SecretString {
 public:
  SecretString() = default;
  explicit SecretString(std::string value);
  SecretString(const SecretString&) = delete;
  SecretString& operator=(const SecretString&) = delete;
  SecretString(SecretString&& other) noexcept;
  SecretString& operator=(SecretString&& other) noexcept;
  ~SecretString();

  [[nodiscard]] std::string_view view() const noexcept { return data_; }
  [[nodiscard]] bool empty() const noexcept { return data_.empty(); }
  [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
  explicit operator bool() const noexcept { return !data_.empty(); }
  void wipe() noexcept;

 private:
  std::string data_;
};

enum class Role { kSystem, kUser, kAssistant, kToolResult };

const char* role_name(Role role) noexcept;
std::optional<Role> role_from_name(std::string_view name);

struct ToolCallRecord {
  std::string id;
  std::string name;
  std::string arguments;
};

struct AgentUsage {
  std::optional<double> inputTokens;
  std::optional<double> outputTokens;
  std::optional<double> totalTokens;
};

using UsageSnapshot = AgentUsage;

struct AgentMessage {
  Role role = Role::kUser;
  zeta::runtime::Value content;
  std::optional<std::string> thinking;
  std::optional<std::vector<ToolCallRecord>> toolCalls;
  std::optional<std::string> toolCallId;
  std::optional<std::string> toolName;
  std::optional<AgentUsage> usage;
  std::optional<double> durationMs;
  std::optional<std::string> responseId;
};

struct ToolParameter {
  std::string name;
  std::string type;
  std::string description;
  std::optional<bool> required;
};

struct AgentToolSchema {
  std::string name;
  std::string description;
  std::vector<ToolParameter> parameters;
  std::optional<zeta::runtime::Value> inputSchema;
  std::optional<zeta::runtime::Value> outputSchema;
};

enum class AgentStopReason { kStop, kLength, kError, kAborted };

const char* agent_stop_reason_name(AgentStopReason reason) noexcept;

struct AgentStreamChunk {
  enum class Kind { kTextString, kText, kReasoning, kToolCall, kDone, kError };

  Kind kind = Kind::kTextString;
  // kTextString / kText / kReasoning payload.
  std::string text;
  // kToolCall fields.
  std::optional<std::string> id;
  std::optional<std::string> arguments;
  std::string name;
  // kDone fields (also reused as chunk-level fields for kError).
  AgentStopReason stopReason = AgentStopReason::kStop;
  std::optional<AgentUsage> usage;
  std::optional<double> durationMs;
  std::optional<std::string> responseId;
  // kError payload.
  AgentStreamError error;

  // TS emitted rule: a chunk counts as emitted output unless it is
  // an empty string chunk.
  [[nodiscard]] bool emitted() const noexcept {
    return kind != Kind::kTextString || !text.empty();
  }

  static AgentStreamChunk text_string(std::string value) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kTextString;
    chunk.text = std::move(value);
    return chunk;
  }
  static AgentStreamChunk text_object(std::string value) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kText;
    chunk.text = std::move(value);
    return chunk;
  }
  static AgentStreamChunk reasoning(std::string value) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kReasoning;
    chunk.text = std::move(value);
    return chunk;
  }
  static AgentStreamChunk tool_call(std::optional<std::string> call_id,
                                    std::string call_name,
                                    std::optional<std::string> call_arguments) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kToolCall;
    chunk.id = std::move(call_id);
    chunk.name = std::move(call_name);
    chunk.arguments = std::move(call_arguments);
    return chunk;
  }
  static AgentStreamChunk done(AgentStopReason reason) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kDone;
    chunk.stopReason = reason;
    return chunk;
  }
  static AgentStreamChunk error_chunk(AgentStreamError value) {
    AgentStreamChunk chunk;
    chunk.kind = Kind::kError;
    chunk.error = std::move(value);
    return chunk;
  }
};

struct AgentStreamRequest {
  std::vector<AgentMessage> messages;
  std::optional<std::string> provider;
  std::optional<std::string> model;
  std::optional<std::vector<AgentToolSchema>> tools;
  std::optional<std::string> reasoningEffort;
  CancellationToken signal;
};

// Consumer sink: returning false stops iteration (the TS consumer
// breaking the async iteration), aborting the underlying transfer.
using ChunkSink = std::function<bool(const AgentStreamChunk&)>;

using AgentStreamFn =
    std::function<void(const AgentStreamRequest&, const ChunkSink&)>;

// TS protocol.ts helpers (used by adapters; also public surface).
double now_millis();

AgentStreamChunk done_chunk(AgentStopReason stop_reason,
                            const zeta::runtime::Value& usage_value,
                            const std::optional<std::string>& response_id,
                            double started_at_ms);

AgentStreamChunk make_error_chunk(AgentStreamError error);

AgentStreamChunk incomplete_stream_chunk(
    const std::string& provider,
    const std::optional<std::string>& response_id,
    std::optional<double> started_at_ms);

AgentStreamError http_error(const std::string& provider, int status,
                           const std::optional<std::string>& retry_after);

zeta::runtime::Value to_tool_parameters(const AgentToolSchema& schema);

}  // namespace zeta::providers