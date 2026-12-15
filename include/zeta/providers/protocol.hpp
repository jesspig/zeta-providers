#pragma once

// Wire-neutral chat protocol types (IF-01). Events are normalized once
// in this library (DR-01); downstream consumers never interpret raw
// provider frames.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zeta::providers {

enum class Role { kSystem, kUser, kAssistant, kTool };

const char* role_name(Role role) noexcept;
std::optional<Role> role_from_name(std::string_view name);

struct Message {
  Role role = Role::kUser;
  std::string content;
  std::string name;  // optional sender name, omitted when empty
};

struct Usage {
  std::uint64_t prompt_tokens = 0;
  std::uint64_t completion_tokens = 0;
  std::uint64_t total_tokens = 0;
};

enum class EventType { kMessageStart, kTextDelta, kFinish };

const char* event_type_name(EventType type) noexcept;

// One normalized stream event. Exactly the fields relevant to the
// event type are populated: kMessageStart carries message_id, model
// and role; kTextDelta carries text; kFinish carries finish_reason
// and usage. sequence is the provider frame sequence when the wire
// provides one, otherwise a locally assigned ordinal starting at 1;
// it is monotonically increasing within one logical request and is
// the basis for resume de-duplication.
struct StreamEvent {
  EventType type = EventType::kTextDelta;
  std::uint64_t sequence = 0;
  std::string message_id;
  std::string model;
  std::string role;
  std::string text;
  std::string finish_reason;
  Usage usage{};
};

struct ChatRequest {
  std::string model;
  std::vector<Message> messages;
  std::optional<double> temperature;
  std::optional<std::int64_t> max_tokens;
  // Logical-request idempotency key sent as the Idempotency-Key
  // header on every attempt (including resumes). Empty generates one.
  std::string idempotency_key;
};

struct CompletionInfo {
  std::string message_id;
  std::string model;
  std::string text;  // concatenation of all delivered text deltas
  std::string finish_reason;
  Usage usage{};
  int attempts = 0;
  std::uint64_t events_delivered = 0;
  std::string idempotency_key;
};

}  // namespace zeta::providers