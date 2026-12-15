#include "sse_parser.hpp"
#include "test_util.hpp"

#include <string>
#include <vector>

namespace {

using zeta::providers::SseFrame;

std::vector<SseFrame> collect(const std::string& input, std::size_t split) {
  zeta::providers::SseParser parser;
  std::vector<SseFrame> frames;
  const auto callback = [&frames](const SseFrame& frame) {
    frames.push_back(frame);
    return true;
  };
  CHECK(parser.feed(std::string_view(input).substr(0, split), callback));
  CHECK(parser.feed(std::string_view(input).substr(split), callback));
  CHECK(!parser.error());
  return frames;
}

void check_corpus_frames(const std::vector<SseFrame>& frames) {
  CHECK_EQ_INT(frames.size(), 2);
  if (frames.size() != 2) return;
  CHECK(frames[0].id.has_value());
  if (frames[0].id) CHECK_EQ_INT(*frames[0].id, 7);
  CHECK_STREQ(frames[0].event, "message");
  CHECK_STREQ(frames[0].data, "{\"a\":1}\nsecond");
  CHECK(frames[1].id.has_value());
  if (frames[1].id) CHECK_EQ_INT(*frames[1].id, 9);
  CHECK_STREQ(frames[1].data, "[DONE]");
}

}  // namespace

int main() {
  const std::string corpus =
      ": comment\n"
      "event: message\n"
      "id: 7\n"
      "data: {\"a\":1}\n"
      "data: second\r\n"
      "\r\n"
      "id: 9\n"
      "data: [DONE]\n"
      "\n";

  // Every possible two-part split must yield identical frames.
  for (std::size_t split = 0; split <= corpus.size(); ++split) {
    check_corpus_frames(collect(corpus, split));
  }

  // Byte-at-a-time feeding (CRLF pairs split across chunks).
  {
    zeta::providers::SseParser parser;
    std::vector<SseFrame> frames;
    const auto callback = [&frames](const SseFrame& frame) {
      frames.push_back(frame);
      return true;
    };
    for (const char ch : corpus) {
      CHECK(parser.feed(std::string_view(&ch, 1), callback));
    }
    check_corpus_frames(frames);
  }

  // Seeded random chunking over the same corpus.
  {
    std::uint32_t state = 12345U;
    const auto next_rand = [&state]() {
      state = state * 1664525U + 1013904223U;
      return state;
    };
    for (int iteration = 0; iteration < 200; ++iteration) {
      zeta::providers::SseParser parser;
      std::vector<SseFrame> frames;
      const auto callback = [&frames](const SseFrame& frame) {
        frames.push_back(frame);
        return true;
      };
      std::size_t offset = 0;
      while (offset < corpus.size()) {
        std::size_t chunk = 1 + next_rand() % 11U;
        if (chunk > corpus.size() - offset) chunk = corpus.size() - offset;
        CHECK(parser.feed(std::string_view(corpus).substr(offset, chunk),
                          callback));
        offset += chunk;
      }
      check_corpus_frames(frames);
    }
  }

  // Incomplete trailing frame is discarded at finish, not dispatched.
  {
    zeta::providers::SseParser parser;
    std::vector<SseFrame> frames;
    const auto callback = [&frames](const SseFrame& frame) {
      frames.push_back(frame);
      return true;
    };
    CHECK(parser.feed("data: hello\n\npartial", callback));
    parser.finish();
    CHECK_EQ_INT(frames.size(), 1);
    if (!frames.empty()) CHECK_STREQ(frames[0].data, "hello");
  }

  // Callback abort stops processing the remainder of the chunk.
  {
    zeta::providers::SseParser parser;
    int seen = 0;
    const auto stopping = [&seen](const SseFrame&) {
      ++seen;
      return false;
    };
    CHECK(!parser.feed("data: one\n\ndata: two\n\n", stopping));
    CHECK_EQ_INT(seen, 1);
    CHECK(!parser.error());
  }

  // Oversized frame fails closed instead of buffering without bound.
  {
    zeta::providers::SseParser parser(16);
    const auto callback = [](const SseFrame&) { return true; };
    CHECK(!parser.feed("data: 012345678901234567890\n", callback));
    CHECK(parser.error());
  }

  // Non-numeric ids are ignored; event without data is not dispatched.
  {
    zeta::providers::SseParser parser;
    std::vector<SseFrame> frames;
    const auto callback = [&frames](const SseFrame& frame) {
      frames.push_back(frame);
      return true;
    };
    CHECK(parser.feed("id: abc\nevent: ping\n\nid: 3\ndata: x\n\n",
                      callback));
    CHECK_EQ_INT(frames.size(), 1);
    if (!frames.empty()) {
      CHECK(frames[0].id.has_value());
      if (frames[0].id) CHECK_EQ_INT(*frames[0].id, 3);
    }
  }

  return zp_test::finish("sse_parser");
}