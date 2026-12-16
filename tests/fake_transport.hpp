#pragma once

// Scriptable FetchTransport shared by the provider spec tests.

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "zeta/providers/fetch.hpp"

namespace zp_test {

struct FakeTransport final : zeta::providers::FetchTransport {
  int status = 200;
  std::vector<std::pair<std::string, std::string>> response_headers;
  bool body_present = true;
  std::string body;
  std::size_t chunk_size = 0;
  zeta::providers::FetchRequest captured;
  int calls = 0;
  // Runs before the response is produced; may throw or mutate fields.
  std::function<void(int, FakeTransport&)> on_call;

  void perform(
      const zeta::providers::FetchRequest& request,
      const std::function<bool(const zeta::providers::HttpResponseHead&)>& head_sink,
      const std::function<bool(std::string_view)>& body_sink,
      zeta::providers::FetchOutcome& outcome) override {
    ++calls;
    captured = request;
    if (on_call) on_call(calls, *this);
    zeta::providers::HttpResponseHead head;
    head.status = status;
    head.headers = response_headers;
    head.body_present = body_present;
    if (!head_sink(head)) { outcome.aborted = true; return; }
    const std::size_t step =
        chunk_size == 0 ? (body.empty() ? 1 : body.size()) : chunk_size;
    std::size_t offset = 0;
    while (offset < body.size()) {
      const std::size_t take = std::min(step, body.size() - offset);
      if (!body_sink(std::string_view(body).substr(offset, take))) {
        outcome.aborted = true;
        return;
      }
      offset += take;
    }
  }
};

}  // namespace zp_test
