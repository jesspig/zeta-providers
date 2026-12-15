#pragma once

// Provider-frame normalization (internal, DR-01): translates one
// SSE data payload in the supported chat-chunk shape into zero or
// more normalized StreamEvents. All sequence state lives here so a
// resumed stream de-duplicates replayed frames by sequence number.
//
// Supported payload subset (the stand-in boundary):
//   {"id": string, "model": string,
//    "choices": [{"delta": {"role": string, "content": string},
//                 "finish_reason": string|null}],
//    "usage": {"prompt_tokens": n, "completion_tokens": n,
//            "total_tokens": n}}
//   {"error": {...}}        -> provider error
//   [DONE]                  -> end of stream
// Fields outside this subset (tool calls, reasoning, annotations)
// are deliberately ignored at this layer.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "sse_parser.hpp"
#include "zeta/providers/protocol.hpp"

namespace zeta::providers {

enum class NormalizeStatus {
  kOk,            // frame consumed (event(s) may have been emitted)
  kDuplicate,     // sequence already delivered; frame dropped
  kDone,          // [DONE] terminator consumed
  kAborted,       // emit callback requested abort (cancel/hook failure)
  kInvalidPayload,
  kProviderError,
};

class EventNormalizer {
 public:
  // Returning false aborts delivery; the caller maps that to its own
  // outcome (cancellation or hook failure).
  using Emit = std::function<bool(const StreamEvent&)>;

  NormalizeStatus consume(const SseFrame& frame, const Emit& emit);

  [[nodiscard]] bool started() const noexcept { return started_; }
  [[nodiscard]] bool finished() const noexcept { return finished_; }
  [[nodiscard]] bool done() const noexcept { return done_; }
  [[nodiscard]] const std::string& message_id() const noexcept {
    return message_id_;
  }
  [[nodiscard]] const std::string& model() const noexcept { return model_; }
  [[nodiscard]] const std::string& text() const noexcept { return text_; }
  [[nodiscard]] const std::string& finish_reason() const noexcept {
    return finish_reason_;
  }
  [[nodiscard]] Usage usage() const noexcept { return usage_; }
  [[nodiscard]] std::optional<std::uint64_t> watermark() const noexcept {
    return watermark_;
  }

 private:
  bool started_ = false;
  bool finished_ = false;
  bool done_ = false;
  std::uint64_t ordinal_ = 0;
  std::optional<std::uint64_t> watermark_;
  std::string message_id_;
  std::string model_;
  std::string text_;
  std::string finish_reason_;
  Usage usage_{};
};

}  // namespace zeta::providers