#pragma once

// Incremental SSE payload reader with TS readSsePayloads semantics
// (sse-frames.ts): frames split only on a blank LF line, each
// data: line yields its own trimmed payload (multi-line data is
// NOT joined), empty payloads are skipped, and an unterminated
// trailing frame at EOF is discarded.

#include <cctype>
#include <functional>
#include <string>
#include <string_view>

namespace zeta::providers {

class SsePayloadReader {
 public:
  // Returning false stops feeding immediately (consumer abort).
  using Callback = std::function<bool(const std::string& payload)>;

  bool feed(std::string_view bytes, const Callback& callback) {
    buffer_.append(bytes);
    while (true) {
      const std::size_t split = buffer_.find("\n\n");
      if (split == std::string::npos) return true;
      const std::string frame = buffer_.substr(0, split);
      buffer_.erase(0, split + 2);
      std::size_t start = 0;
      while (start <= frame.size()) {
        const std::size_t newline = frame.find(10, start);
        const std::size_t end =
            newline == std::string::npos ? frame.size() : newline;
        const std::string_view line(frame.data() + start, end - start);
        if (line.rfind("data:", 0) == 0) {
          const std::string payload = trim(line.substr(5));
          if (!payload.empty() && !callback(payload)) return false;
        }
        if (newline == std::string::npos) break;
        start = newline + 1;
      }
    }
  }

  void finish() noexcept { buffer_.clear(); }

 private:
  static std::string trim(std::string_view text) {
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

  std::string buffer_;
};

}  // namespace zeta::providers