#pragma once

// Incremental Server-Sent Events parser (internal). Input bytes may
// be split at arbitrary positions, including inside lines, CRLF
// pairs and multi-byte characters; incomplete lines are buffered.
// A frame is dispatched on the blank line terminating it. At end of
// stream an incomplete frame is discarded, never dispatched.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace zeta::providers {

struct SseFrame {
  std::optional<std::uint64_t> id;  // numeric id field of this frame
  std::string event;
  std::string data;  // payload lines joined with newlines
};

class SseParser {
 public:
  // Returning false stops processing of the rest of the current
  // chunk immediately (the caller is aborting the transfer).
  using Callback = std::function<bool(const SseFrame&)>;

  explicit SseParser(std::size_t max_frame_bytes = std::size_t{1} << 20)
      : max_frame_bytes_(max_frame_bytes) {}

  // Feeds one chunk. Returns false when the callback aborted or the
  // parser failed (oversized frame); error() distinguishes failure.
  bool feed(std::string_view bytes, const Callback& callback);

  // Discards any buffered partial line/frame without dispatching.
  void finish() noexcept;
  void reset() noexcept;

  [[nodiscard]] bool error() const noexcept { return failed_; }

 private:
  bool process_line(std::string_view line, const Callback& callback);
  bool dispatch(const Callback& callback);
  void reset_frame() noexcept;

  std::size_t max_frame_bytes_;
  std::string buffer_;
  std::string data_;
  std::string event_;
  std::optional<std::uint64_t> id_;
  bool failed_ = false;
};

}  // namespace zeta::providers