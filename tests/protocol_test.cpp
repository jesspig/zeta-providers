#include "test_util.hpp"
#include "zeta/providers/providers.hpp"

#include <string>

int main() {
  using zeta::providers::AgentStopReason;
  using zeta::providers::done_chunk;
  using zeta::providers::http_error;
  using zeta::providers::incomplete_stream_chunk;
  using zeta::providers::to_tool_parameters;
  using zeta::runtime::Value;

  // P11 usage multi-key normalization (protocol.ts normalizeUsage).
  {
    const Value usage = Value::object({
        {"promptTokenCount", Value::i64(3)},
        {"candidatesTokenCount", Value::i64(9)},
        {"totalTokenCount", Value::i64(12)}});
    const auto chunk = done_chunk(AgentStopReason::kLength, usage,
                                  std::optional<std::string>("g1"), 0.0);
    CHECK(chunk.usage.has_value());
    if (chunk.usage) {
      CHECK(chunk.usage->inputTokens.has_value() && *chunk.usage->inputTokens == 3.0);
      CHECK(chunk.usage->outputTokens.has_value() && *chunk.usage->outputTokens == 9.0);
      CHECK(chunk.usage->totalTokens.has_value() && *chunk.usage->totalTokens == 12.0);
    }
    CHECK(chunk.durationMs.has_value() && *chunk.durationMs >= 0.0);
    CHECK(chunk.responseId.has_value() && *chunk.responseId == "g1");
  }
  {
    // Alternate key spellings + total fallback to input+output.
    const Value usage = Value::object({
        {"input_tokens", Value::i64(4)},
        {"output_tokens", Value::i64(6)}});
    const auto chunk = done_chunk(AgentStopReason::kStop, usage, std::nullopt, 0.0);
    CHECK(chunk.usage.has_value());
    if (chunk.usage) {
      CHECK(chunk.usage->totalTokens.has_value() && *chunk.usage->totalTokens == 10.0);
    }
    CHECK(!chunk.responseId.has_value());
  }
  {
    const Value empty = Value::object({});
    const auto chunk = done_chunk(AgentStopReason::kStop, empty, std::nullopt, 0.0);
    CHECK(!chunk.usage.has_value());
    const Value not_object = Value::string("nope");
    const auto chunk2 = done_chunk(AgentStopReason::kStop, not_object, std::nullopt, 0.0);
    CHECK(!chunk2.usage.has_value());
  }

  // httpError code table + message format (protocol.ts).
  {
    const auto e429 = http_error("openai", 429, std::string("2"));
    CHECK_STREQ(e429.code, "rate_limit");
    CHECK_STREQ(e429.message, "OPENAI_HTTP_429");
    CHECK(e429.retryAfterMs.has_value() && *e429.retryAfterMs == 2000.0);
    CHECK_STREQ(http_error("groq", 401, std::nullopt).code, "auth");
    CHECK_STREQ(http_error("groq", 403, std::nullopt).code, "auth");
    CHECK_STREQ(http_error("groq", 503, std::nullopt).code, "server");
    CHECK_STREQ(http_error("groq", 400, std::nullopt).code, "invalid_request");
    CHECK_STREQ(http_error("groq", 302, std::nullopt).code, "http_error");
    CHECK_STREQ(http_error("groq", 401, std::nullopt).message, "GROQ_HTTP_401");
  }

  // incomplete_stream shape (terminal.spec).
  {
    const auto chunk = incomplete_stream_chunk(
        "openai", std::optional<std::string>("r1"), std::nullopt);
    CHECK(chunk.kind == zeta::providers::AgentStreamChunk::Kind::kError);
    CHECK_STREQ(chunk.error.code, "incomplete_stream");
    CHECK_STREQ(chunk.error.message, "no_completion");
    CHECK(chunk.error.provider.has_value() && *chunk.error.provider == "openai");
    CHECK(chunk.error.responseId.has_value() && *chunk.error.responseId == "r1");
    CHECK(!chunk.error.durationMs.has_value());
  }

  // toToolParameters: inputSchema passthrough vs synthesized schema.
  {
    zeta::providers::AgentToolSchema schema;
    schema.name = "read";
    schema.description = "read file";
    schema.parameters = {{
        "path", "string", "p", true},
        {"verbose", "boolean", "v", std::nullopt}};
    const Value params = to_tool_parameters(schema);
    const Value* required = params.find("required");
    CHECK(required != nullptr && required->is_array());
    if (required != nullptr && required->is_array()) {
      CHECK_EQ_INT(required->size(), 1);
    }
    const Value* additional = params.find("additionalProperties");
    CHECK(additional != nullptr && additional->as_bool().value_or(true) == false);
    schema.inputSchema = Value::object({{"type", Value::string("custom")}});
    const Value passthrough = to_tool_parameters(schema);
    const Value* type_value = passthrough.find("type");
    CHECK(type_value != nullptr && type_value->as_string() != nullptr &&
          *type_value->as_string() == "custom");
  }

  return zp_test::finish("protocol");
}