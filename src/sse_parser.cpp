#include "sse_parser.hpp"

#include <limits>

namespace zeta::providers {

namespace {

bool parse_decimal_id(std::string_view text, std::uint64_t* out) {
  if (text.empty()) return false;
  std::uint64_t value = 0;
  for (const char ch : text) {
    if (ch < '0' || ch > '9') return false;
    const auto digit = static_cast<std::uint64_t>(ch - '0');
    if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10U) {
      return false;
    }
    value = value * 10U + digit;
  }
  *out = value;
  return true;
}

}  // namespace

void SseParser::reset_frame() noexcept {
  data_.clear();
  event_.clear();
  id_.reset();
}

void SseParser::finish() noexcept {
  buffer_.clear();
  reset_frame();
}

void SseParser::reset() noexcept {
  finish();
  failed_ = false;
}

bool SseParser::dispatch(const Callback& callback) {
  if (data_.empty()) {
    reset_frame();
    return true;
  }
  SseFrame frame;
  frame.id = id_;
  frame.event = event_;
  frame.data = data_;
  if (!frame.data.empty() && frame.data.back() == '\n') {
    frame.data.pop_back();
  }
  reset_frame();
  return callback(frame);
}

bool SseParser::process_line(std::string_view line, const Callback& callback) {
  if (line.empty()) {
    return dispatch(callback);
  }
  if (line.front() == ':') {
    return true;  // comment line
  }
  std::string_view field = line;
  std::string_view value;
  const std::size_t colon = line.find(':');
  if (colon != std::string_view::npos) {
    field = line.substr(0, colon);
    value = line.substr(colon + 1);
    if (!value.empty() && value.front() == ' ') {
      value.remove_prefix(1);
    }
  }
  if (field == "data") {
    data_.append(value);
    data_.push_back('\n');
    // Trailing newline of the final data line is stripped at
    // dispatch, so charge one byte less against the cap here.
    if (data_.size() > max_frame_bytes_ + 1) {
      failed_ = true;
      return false;
    }
  } else if (field == "event") {
    event_.assign(value);
  } else if (field == "id") {
    std::uint64_t parsed = 0;
    if (parse_decimal_id(value, &parsed)) {
      id_ = parsed;
    }
  }
  // Unknown fields (including retry:) are ignored.
  return true;
}

bool SseParser::feed(std::string_view bytes, const Callback& callback) {
  if (failed_) return false;
  buffer_.append(bytes);
  while (true) {
    const std::size_t newline = buffer_.find('\n');
    if (newline == std::string::npos) {
      // A lone CR terminates a line too, unless it may be the first
      // half of a CRLF pair split across chunks.
      const std::size_t cr = buffer_.find('\r');
      if (cr != std::string::npos && cr + 1 < buffer_.size()) {
        std::string line = buffer_.substr(0, cr);
        buffer_.erase(0, cr + 1);
        if (!process_line(line, callback)) return false;
        continue;
      }
      break;
    }
    std::string line = buffer_.substr(0, newline);
    buffer_.erase(0, newline + 1);
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!process_line(line, callback)) return false;
  }
  if (buffer_.size() > max_frame_bytes_) {
    failed_ = true;
    return false;
  }
  return true;
}

}  // namespace zeta::providers