#include "normalize.hpp"
#include "test_util.hpp"

#include <string>
#include <vector>

namespace {

using zeta::providers::EventNormalizer;
using zeta::providers::EventType;
using zeta::providers::NormalizeStatus;
using zeta::providers::SseFrame;
using zeta::providers::StreamEvent;

SseFrame frame(std::uint64_t id, const std::string& data) {
  SseFrame result;
  result.id = id;
  result.data = data;
  return result;
}

const std::string kRoleFrame = "{\"id\":\"msg-1\",\"model\":\"standin-1\",\"choices\":[{\"delta\":{\"role\":\"assistant\"},\"finish_reason\":null}]}";
const std::string kContentHel = "{\"choices\":[{\"delta\":{\"content\":\"Hel\"},\"finish_reason\":null}]}";
const std::string kContentLo = "{\"choices\":[{\"delta\":{\"content\":\"lo\"},\"finish_reason\":null}]}";
const std::string kFinishFrame = "{\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}";

}  // namespace

int main() {
  {
    EventNormalizer normalizer;
    std::vector<StreamEvent> events;
    const auto emit = [&events](const StreamEvent& event) {
      events.push_back(event);
      return true;
    };
    CHECK(normalizer.consume(frame(1, kRoleFrame), emit) == NormalizeStatus::kOk);
    CHECK(normalizer.consume(frame(2, kContentHel), emit) == NormalizeStatus::kOk);
    CHECK(normalizer.consume(frame(3, kContentLo), emit) == NormalizeStatus::kOk);
    CHECK(normalizer.consume(frame(4, kFinishFrame), emit) == NormalizeStatus::kOk);
    SseFrame done;
    done.data = "[DONE]";
    CHECK(normalizer.consume(done, emit) == NormalizeStatus::kDone);

    CHECK_EQ_INT(events.size(), 4);
    if (events.size() == 4) {
      CHECK(events[0].type == EventType::kMessageStart);
      CHECK_EQ_INT(events[0].sequence, 1);
      CHECK_STREQ(events[0].message_id, "msg-1");
      CHECK_STREQ(events[0].model, "standin-1");
      CHECK_STREQ(events[0].role, "assistant");
      CHECK(events[1].type == EventType::kTextDelta);
      CHECK_STREQ(events[1].text, "Hel");
      CHECK(events[2].type == EventType::kTextDelta);
      CHECK_STREQ(events[2].text, "lo");
      CHECK(events[3].type == EventType::kFinish);
      CHECK_STREQ(events[3].finish_reason, "stop");
      CHECK_EQ_INT(events[3].usage.total_tokens, 5);
    }
    CHECK_STREQ(normalizer.text(), "Hello");
    CHECK(normalizer.started() && normalizer.finished() && normalizer.done());
    CHECK(normalizer.watermark().has_value());
    if (normalizer.watermark()) CHECK_EQ_INT(*normalizer.watermark(), 4);

    // Replay of an already-delivered sequence is dropped silently.
    const std::size_t before = events.size();
    CHECK(normalizer.consume(frame(2, kContentHel), emit) == NormalizeStatus::kDuplicate);
    CHECK_EQ_INT(events.size(), before);
    CHECK_STREQ(normalizer.text(), "Hello");
  }

  // Content before any role frame synthesizes the start with the
  // default assistant role, preserving start-before-delta order.
  {
    EventNormalizer normalizer;
    std::vector<StreamEvent> events;
    const auto emit = [&events](const StreamEvent& event) {
      events.push_back(event);
      return true;
    };
    SseFrame idless;
    idless.data = "{\"choices\":[{\"delta\":{\"content\":\"x\"},\"finish_reason\":null}]}";
    CHECK(normalizer.consume(idless, emit) == NormalizeStatus::kOk);
    CHECK_EQ_INT(events.size(), 2);
    if (events.size() == 2) {
      CHECK(events[0].type == EventType::kMessageStart);
      CHECK_STREQ(events[0].role, "assistant");
      CHECK_EQ_INT(events[0].sequence, 1);
      CHECK_EQ_INT(events[1].sequence, 1);
    }
  }

  // Malformed payloads and provider error objects are terminal
  // classifications, never silently dropped.
  {
    EventNormalizer normalizer;
    const auto emit = [](const StreamEvent&) { return true; };
    CHECK(normalizer.consume(frame(1, "{not json"), emit) == NormalizeStatus::kInvalidPayload);
    CHECK(normalizer.consume(frame(2, "{\"error\":{\"message\":\"boom\"}}"), emit) == NormalizeStatus::kProviderError);
    CHECK(normalizer.consume(frame(3, "{\"choices\":[]}"), emit) == NormalizeStatus::kInvalidPayload);
  }

  // Emit abort propagates as kAborted.
  {
    EventNormalizer normalizer;
    const auto rejecting = [](const StreamEvent&) { return false; };
    CHECK(normalizer.consume(frame(1, kRoleFrame), rejecting) == NormalizeStatus::kAborted);
  }

  return zp_test::finish("normalize");
}