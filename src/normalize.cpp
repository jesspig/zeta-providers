#include "normalize.hpp"

#include "zeta/runtime/json.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

namespace {

std::uint64_t json_u64_or(const zeta::runtime::Value* value, std::uint64_t fallback) {
  if (value == nullptr) return fallback;
  if (const auto u = value->as_u64()) return *u;
  if (const auto i = value->as_i64()) {
    return *i < 0 ? fallback : static_cast<std::uint64_t>(*i);
  }
  return fallback;
}

const std::string* json_string(const zeta::runtime::Value* value) {
  if (value == nullptr) return nullptr;
  return value->as_string();
}

}  // namespace

NormalizeStatus EventNormalizer::consume(const SseFrame& frame, const Emit& emit) {
  if (frame.data == "[DONE]") {
    done_ = true;
    return NormalizeStatus::kDone;
  }

  // Replay de-duplication across resume attempts.
  if (frame.id.has_value() && watermark_.has_value() &&
      *frame.id <= *watermark_) {
    return NormalizeStatus::kDuplicate;
  }

  const auto parsed = zeta::runtime::parse_json(frame.data);
  if (!parsed.ok()) {
    return NormalizeStatus::kInvalidPayload;
  }
  const zeta::runtime::Value& root = *parsed.value;
  if (!root.is_object()) {
    return NormalizeStatus::kInvalidPayload;
  }
  if (const auto* error_value = root.find("error");
      error_value != nullptr && !error_value->is_null()) {
    return NormalizeStatus::kProviderError;
  }
  const auto* choices = root.find("choices");
  if (choices == nullptr || !choices->is_array() || choices->size() == 0) {
    return NormalizeStatus::kInvalidPayload;
  }
  const zeta::runtime::Value& choice = (*choices->as_array())[0];
  if (!choice.is_object()) {
    return NormalizeStatus::kInvalidPayload;
  }

  if (message_id_.empty()) {
    if (const auto* id = json_string(root.find("id"))) message_id_ = *id;
  }
  if (model_.empty()) {
    if (const auto* model = json_string(root.find("model"))) model_ = *model;
  }

  const std::uint64_t sequence =
      frame.id.has_value() ? *frame.id : ++ordinal_;
  watermark_ = sequence;

  const zeta::runtime::Value* delta = choice.find("delta");
  const bool has_delta = delta != nullptr && delta->is_object();

  if (!started_) {
    std::string role = "assistant";
    if (has_delta) {
      if (const auto* r = json_string(delta->find("role"))) role = *r;
    }
    started_ = true;
    StreamEvent event;
    event.type = EventType::kMessageStart;
    event.sequence = sequence;
    event.message_id = message_id_;
    event.model = model_;
    event.role = role;
    if (!emit(event)) return NormalizeStatus::kAborted;
  }

  if (has_delta) {
    if (const auto* content = json_string(delta->find("content"));
        content != nullptr && !content->empty()) {
      text_ += *content;
      StreamEvent event;
      event.type = EventType::kTextDelta;
      event.sequence = sequence;
      event.message_id = message_id_;
      event.model = model_;
      event.text = *content;
      if (!emit(event)) return NormalizeStatus::kAborted;
    }
  }

  if (const auto* finish = json_string(choice.find("finish_reason"));
      finish != nullptr && !finished_) {
    finished_ = true;
    finish_reason_ = *finish;
    if (const auto* usage_value = root.find("usage");
        usage_value != nullptr && usage_value->is_object()) {
      usage_.prompt_tokens =
          json_u64_or(usage_value->find("prompt_tokens"), usage_.prompt_tokens);
      usage_.completion_tokens = json_u64_or(
          usage_value->find("completion_tokens"), usage_.completion_tokens);
      usage_.total_tokens =
          json_u64_or(usage_value->find("total_tokens"), usage_.total_tokens);
    }
    StreamEvent event;
    event.type = EventType::kFinish;
    event.sequence = sequence;
    event.message_id = message_id_;
    event.model = model_;
    event.finish_reason = finish_reason_;
    event.usage = usage_;
    if (!emit(event)) return NormalizeStatus::kAborted;
  }

  return NormalizeStatus::kOk;
}

}  // namespace zeta::providers