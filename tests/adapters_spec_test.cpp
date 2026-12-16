#include "test_util.hpp"
#include "zeta/providers/providers.hpp"
#include "zeta/runtime/json.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace zeta::providers;
using zeta::runtime::Value;

struct FakeTransport final : FetchTransport {
  int status = 200;
  std::vector<std::pair<std::string, std::string>> response_headers;
  bool body_present = true;
  std::string body;
  std::size_t chunk_size = 0;
  FetchRequest captured;
  int calls = 0;

  void perform(const FetchRequest& request,
               const std::function<bool(const HttpResponseHead&)>& head_sink,
               const std::function<bool(std::string_view)>& body_sink,
               FetchOutcome& outcome) override {
    ++calls;
    captured = request;
    HttpResponseHead head;
    head.status = status;
    head.headers = response_headers;
    head.body_present = body_present;
    if (!head_sink(head)) { outcome.aborted = true; return; }
    const std::size_t step = chunk_size == 0 ? (body.empty() ? 1 : body.size()) : chunk_size;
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

std::shared_ptr<FakeTransport> fake_with_body(std::string body) {
  auto fake = std::make_shared<FakeTransport>();
  fake->body = std::move(body);
  return fake;
}

std::vector<AgentStreamChunk> collect(const AgentStreamFn& fn,
                                      const AgentStreamRequest& request) {
  std::vector<AgentStreamChunk> chunks;
  fn(request, [&chunks](const AgentStreamChunk& chunk) {
    chunks.push_back(chunk);
    return true;
  });
  return chunks;
}

std::vector<std::string> texts_of(const std::vector<AgentStreamChunk>& chunks) {
  std::vector<std::string> texts;
  for (const auto& chunk : chunks) {
    if (chunk.kind == AgentStreamChunk::Kind::kTextString) texts.push_back(chunk.text);
  }
  return texts;
}

std::size_t count_kind(const std::vector<AgentStreamChunk>& chunks,
                       AgentStreamChunk::Kind kind) {
  std::size_t count = 0;
  for (const auto& chunk : chunks) if (chunk.kind == kind) ++count;
  return count;
}

std::optional<std::string> captured_header(const FakeTransport& fake,
                                           const std::string& name) {
  for (const auto& header : fake.captured.headers) {
    std::string lowered(header.first);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    std::string wanted = name;
    std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lowered == wanted) return header.second;
  }
  return std::nullopt;
}

Value captured_body(const FakeTransport& fake) {
  if (!fake.captured.body.has_value()) return Value::null();
  const auto parsed = zeta::runtime::parse_json(*fake.captured.body);
  if (!parsed.ok()) return Value::null();
  return std::move(*parsed.value);
}

AgentStreamRequest request_with(std::vector<AgentMessage> messages) {
  AgentStreamRequest request;
  request.messages = std::move(messages);
  return request;
}

AgentMessage user_msg(const std::string& text) {
  AgentMessage message;
  message.role = Role::kUser;
  message.content = Value::string(text);
  return message;
}

}  // namespace

int main() {
  // ---- openai.spec: SSE deltas, request body/headers ----
  {
    auto fake = fake_with_body(
        "data: {\"choices\":[{\"delta\":{\"content\":\"hel\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"lo\"}}]}\n\n"
        "data: [DONE]\n\n");
    const auto fn = create_openai_stream_fn(
        OpenAiConfig{"https://example.test/v1", SecretString("test-key"), "m1", std::nullopt}, fake);
    const auto chunks = collect(fn, request_with({user_msg("hi")}));
    const auto texts = texts_of(chunks);
    CHECK_EQ_INT(texts.size(), 2);
    if (texts.size() == 2) { CHECK_STREQ(texts[0], "hel"); CHECK_STREQ(texts[1], "lo"); }
    CHECK_STREQ(fake->captured.url, "https://example.test/v1/chat/completions");
    const auto auth = captured_header(*fake, "Authorization");
    CHECK(auth.has_value() && *auth == "Bearer test-key");
    const Value body = captured_body(*fake);
    const auto* model = body.find("model");
    CHECK(model != nullptr && model->as_string() != nullptr && *model->as_string() == "m1");
    const auto* stream = body.find("stream");
    CHECK(stream != nullptr && stream->as_bool().value_or(false));
  }

  // ---- openai.spec: reasoning + tool_calls accumulation, tools in body ----
  {
    auto fake = fake_with_body(
        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"think\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"function\":{\"name\":\"read\",\"arguments\":\"{\\\"path\\\":\"}}]}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"a.ts\\\"}\"}}]}}]}\n\n"
        "data: [DONE]\n\n");
    AgentStreamRequest request = request_with({user_msg("read")});
    AgentToolSchema schema;
    schema.name = "read";
    schema.description = "read file";
    schema.parameters = {{"path", "string", "p", true}};
    request.tools = std::vector<AgentToolSchema>{schema};
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://example.test/v1", SecretString("k"), "m1", std::nullopt}, fake),
        request);
    bool saw_reasoning = false;
    bool saw_tool = false;
    for (const auto& chunk : chunks) {
      if (chunk.kind == AgentStreamChunk::Kind::kReasoning && chunk.text == "think") saw_reasoning = true;
      if (chunk.kind == AgentStreamChunk::Kind::kToolCall && chunk.name == "read" &&
          chunk.id.has_value() && *chunk.id == "c1" &&
          chunk.arguments.has_value() && *chunk.arguments == "{\"path\":\"a.ts\"}") {
        saw_tool = true;
      }
    }
    CHECK(saw_reasoning);
    CHECK(saw_tool);
    const Value body = captured_body(*fake);
    const Value* tools = body.find("tools");
    CHECK(tools != nullptr && tools->is_array() && tools->size() == 1);
    const Value* choice = body.find("tool_choice");
    CHECK(choice != nullptr && choice->as_string() != nullptr && *choice->as_string() == "auto");
  }

  // ---- openai.spec: toOpenAiMessages toolResult/tool_calls mapping ----
  {
    AgentMessage assistant;
    assistant.role = Role::kAssistant;
    assistant.content = Value::string("");
    assistant.toolCalls = std::vector<ToolCallRecord>{{"c1", "read", "{}"}};
    AgentMessage result;
    result.role = Role::kToolResult;
    result.content = Value::string("out");
    result.toolCallId = "c1";
    result.toolName = "read";
    const Value messages = to_open_ai_messages({assistant, result});
    CHECK(messages.is_array() && messages.size() == 2);
    if (messages.is_array() && messages.size() == 2) {
      const Value& first = (*messages.as_array())[0];
      const Value* content = first.find("content");
      CHECK(content != nullptr && content->is_null());
      const Value& second = (*messages.as_array())[1];
      const Value* role = second.find("role");
      const Value* call_id = second.find("tool_call_id");
      CHECK(role != nullptr && role->as_string() != nullptr && *role->as_string() == "tool");
      CHECK(call_id != nullptr && call_id->as_string() != nullptr && *call_id->as_string() == "c1");
    }
  }

  // ---- openai.spec: non-2xx sanitized error chunk, no key leak ----
  {
    auto fake = fake_with_body("nope");
    fake->status = 401;
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://example.test/v1", SecretString("test-key"), "m1", std::nullopt}, fake),
        request_with({user_msg("hi")}));
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kError);
    if (!chunks.empty()) {
      CHECK(chunks.back().error.message.find("OPENAI_HTTP_401") != std::string::npos);
      CHECK(chunks.back().error.message.find("test-key") == std::string::npos);
    }
  }

  // ---- conformance: openai finish_reason length + usage + responseId ----
  {
    auto fake = fake_with_body(
        "data: {\"id\":\"chat-1\",\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":\"length\"}]}\n\n"
        "data: {\"id\":\"chat-1\",\"choices\":[],\"usage\":{\"prompt_tokens\":2,\"completion_tokens\":3,\"total_tokens\":5}}\n\n"
        "data: [DONE]\n\n");
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://openai.test/v1", SecretString("k"), "gpt-4o", std::nullopt}, fake),
        request_with({user_msg("hi")}));
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
    if (!chunks.empty()) {
      CHECK(chunks.back().stopReason == AgentStopReason::kLength);
      CHECK(chunks.back().responseId.has_value() && *chunks.back().responseId == "chat-1");
      CHECK(chunks.back().usage.has_value());
      if (chunks.back().usage) {
        CHECK(chunks.back().usage->inputTokens.value_or(-1) == 2.0);
        CHECK(chunks.back().usage->totalTokens.value_or(-1) == 5.0);
      }
    }
  }

  // ---- P10: illegal JSON frame skipped, stream still completes ----
  {
    auto fake = fake_with_body(
        "data: {not json\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
        "data: [DONE]\n\n");
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://example.test/v1", SecretString("k"), "m1", std::nullopt}, fake),
        request_with({user_msg("hi")}));
    const auto texts = texts_of(chunks);
    CHECK_EQ_INT(texts.size(), 1);
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
  }

  // ---- anthropic.spec via dispatch shape: url/headers/system/messages ----
  {
    auto fake = fake_with_body(
        "data: {\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"hel\"}}\n\n"
        "data: {\"type\":\"message_stop\"}\n\n");
    AgentMessage system;
    system.role = Role::kSystem;
    system.content = Value::array({Value::i64(1), Value::null(), Value::string("x")});
    const auto chunks = collect(
        create_anthropic_stream_fn(
            AdapterConfig{"https://anthropic.test/v1", SecretString("dummy"),
                          "claude-sonnet-4-5", "anthropic"}, fake),
        request_with({system, user_msg("hi")}));
    const auto texts = texts_of(chunks);
    CHECK_EQ_INT(texts.size(), 1);
    CHECK_STREQ(fake->captured.url, "https://anthropic.test/v1/messages");
    const auto key = captured_header(*fake, "x-api-key");
    CHECK(key.has_value() && *key == "dummy");
    const Value body = captured_body(*fake);
    const Value* sys = body.find("system");
    // TS String([1,null,"x"]) === "1,,x"
    CHECK(sys != nullptr && sys->as_string() != nullptr && *sys->as_string() == "1,,x");
  }

  // ---- conformance: anthropic usage merge + stop_reason length ----
  {
    auto fake = fake_with_body(
        "data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg-1\",\"usage\":{\"input_tokens\":7,\"output_tokens\":0}}}\n\n"
        "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"max_tokens\"},\"usage\":{\"output_tokens\":8}}\n\n"
        "data: {\"type\":\"message_stop\"}\n\n");
    const auto chunks = collect(
        create_anthropic_stream_fn(
            AdapterConfig{"https://anthropic.test/v1", SecretString("k"), "sonnet", "anthropic"}, fake),
        request_with({user_msg("hi")}));
    CHECK(!chunks.empty() && chunks.back().stopReason == AgentStopReason::kLength);
    if (!chunks.empty() && chunks.back().usage) {
      CHECK(chunks.back().usage->inputTokens.value_or(-1) == 7.0);
      CHECK(chunks.back().usage->outputTokens.value_or(-1) == 8.0);
      CHECK(chunks.back().usage->totalTokens.value_or(-1) == 15.0);
    }
  }

  // ---- google: multi-turn functionResponse grouping (terminal spec) ----
  {
    auto fake = fake_with_body(
        "data: {\"candidates\":[{\"finishReason\":\"STOP\",\"content\":{\"parts\":[{\"functionCall\":{\"name\":\"read\",\"args\":{\"p\":\"a\"}}},{\"functionCall\":{\"name\":\"write\",\"args\":{\"p\":\"b\"}}}]}}],\"responseId\":\"g2\"}\n\n");
    AgentMessage assistant;
    assistant.role = Role::kAssistant;
    assistant.content = Value::string("");
    assistant.toolCalls = std::vector<ToolCallRecord>{
        {"google-call-1", "read", "{\"p\":\"a\"}"},
        {"google-call-2", "write", "{\"p\":\"b\"}"}};
    AgentMessage result_a;
    result_a.role = Role::kToolResult;
    result_a.content = Value::string("A");
    result_a.toolCallId = "google-call-1";
    result_a.toolName = "read";
    AgentMessage result_b;
    result_b.role = Role::kToolResult;
    result_b.content = Value::string("B");
    result_b.toolCallId = "google-call-2";
    result_b.toolName = "write";
    const auto chunks = collect(
        create_google_stream_fn(
            AdapterConfig{"https://google.test/v1beta", SecretString("k"), "flash", "google"}, fake),
        request_with({user_msg("run"), assistant, result_a, result_b}));
    CHECK_EQ_INT(count_kind(chunks, AgentStreamChunk::Kind::kToolCall), 2);
    const Value body = captured_body(*fake);
    const Value* contents = body.find("contents");
    CHECK(contents != nullptr && contents->is_array() && contents->size() == 3);
    if (contents != nullptr && contents->is_array() && contents->size() == 3) {
      const Value& model_entry = (*contents->as_array())[1];
      const Value* role = model_entry.find("role");
      CHECK(role != nullptr && role->as_string() != nullptr && *role->as_string() == "model");
      const Value& responses_entry = (*contents->as_array())[2];
      const Value* parts = responses_entry.find("parts");
      CHECK(parts != nullptr && parts->is_array() && parts->size() == 2);
      if (parts != nullptr && parts->is_array() && parts->size() == 2) {
        const Value* fr = (*parts->as_array())[0].find("functionResponse");
        CHECK(fr != nullptr);
        if (fr != nullptr) {
          const Value* id = fr->find("id");
          CHECK(id != nullptr && id->as_string() != nullptr && *id->as_string() == "google-call-1");
        }
      }
    }
  }

  // ---- responses: completed delivers pending tool_call; incomplete drops it ----
  {
    auto fake = fake_with_body(
        "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":\"function_call\",\"call_id\":\"c1\",\"name\":\"read\"}}\n\n"
        "data: {\"type\":\"response.function_call_arguments.done\",\"output_index\":0,\"arguments\":\"{\\\"a\\\":1}\"}\n\n"
        "data: {\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":{\"type\":\"function_call\",\"call_id\":\"c1\",\"name\":\"read\",\"arguments\":\"{\\\"a\\\":1}\"}}\n\n"
        "data: {\"type\":\"response.completed\",\"response\":{\"status\":\"completed\"}}\n\n");
    AgentMessage assistant;
    assistant.role = Role::kAssistant;
    assistant.content = Value::string("");
    assistant.toolCalls = std::vector<ToolCallRecord>{{"fc_1", "read", "{\"path\":\"/a\"}"}};
    AgentMessage result;
    result.role = Role::kToolResult;
    result.content = Value::string("content");
    result.toolCallId = "fc_1";
    const auto chunks = collect(
        create_openai_responses_stream_fn(
            OpenAiResponsesConfig{"https://api.test/v1", SecretString("k"), "m"}, fake),
        request_with({assistant, result}));
    CHECK_EQ_INT(count_kind(chunks, AgentStreamChunk::Kind::kToolCall), 1);
    const Value body = captured_body(*fake);
    const Value* input = body.find("input");
    CHECK(input != nullptr && input->is_array() && input->size() == 2);
    if (input != nullptr && input->is_array() && input->size() == 2) {
      const Value& call = (*input->as_array())[0];
      const Value* call_type = call.find("type");
      const Value* call_id = call.find("call_id");
      CHECK(call_type != nullptr && call_type->as_string() != nullptr &&
            *call_type->as_string() == "function_call");
      CHECK(call_id != nullptr && call_id->as_string() != nullptr &&
            *call_id->as_string() == "fc_1");
      const Value& output = (*input->as_array())[1];
      const Value* output_type = output.find("type");
      const Value* output_value = output.find("output");
      CHECK(output_type != nullptr && output_type->as_string() != nullptr &&
            *output_type->as_string() == "function_call_output");
      CHECK(output_value != nullptr && output_value->as_string() != nullptr &&
            *output_value->as_string() == "content");
    }
  }
  {
    auto fake = fake_with_body(
        "data: {\"type\":\"response.output_item.added\",\"output_index\":0,\"item\":{\"type\":\"function_call\",\"call_id\":\"c1\",\"name\":\"read\"}}\n\n"
        "data: {\"type\":\"response.incomplete\",\"response\":{\"status\":\"incomplete\"}}\n\n");
    const auto chunks = collect(
        create_openai_responses_stream_fn(
            OpenAiResponsesConfig{"https://api.test/v1", SecretString("k"), "m"}, fake),
        request_with({}));
    CHECK_EQ_INT(count_kind(chunks, AgentStreamChunk::Kind::kToolCall), 0);
    CHECK(!chunks.empty() && chunks.back().stopReason == AgentStopReason::kLength);
  }

  // ---- responses errors: upstream message never leaks (openai-errors.spec) ----
  {
    auto fake = fake_with_body(
        "data: {\"type\":\"error\",\"code\":\"rate_limit\",\"message\":\"SECRET_UPSTREAM_DETAIL user=data\"}\n\n");
    const auto chunks = collect(
        create_openai_responses_stream_fn(
            OpenAiResponsesConfig{"https://api.test/v1", SecretString("k"), "m"}, fake),
        request_with({}));
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kError);
    if (!chunks.empty()) {
      CHECK(chunks.back().error.message.find("OPENAI_RESPONSES_ERROR") != std::string::npos);
      CHECK(chunks.back().error.message.find("SECRET_UPSTREAM_DETAIL") == std::string::npos);
      CHECK(chunks.back().error.message.find("rate_limit") != std::string::npos);
    }
  }

  // ---- P2: anthropic tool_use assembly and history conversion ----
  {
    auto fake = fake_with_body(
        R"(data: {"type":"content_block_start","index":1,"content_block":{"type":"tool_use","id":"tu1","name":"read"}}

data: {"type":"content_block_delta","index":1,"delta":{"type":"input_json_delta","partial_json":"{\"p\":"}}

data: {"type":"content_block_delta","index":1,"delta":{"type":"input_json_delta","partial_json":"\"a\"}"}}

data: {"type":"content_block_stop","index":1}

data: {"type":"message_stop"}

)");
    AgentMessage assistant;
    assistant.role = Role::kAssistant;
    assistant.content = Value::string("");
    assistant.toolCalls = std::vector<ToolCallRecord>{{"tu0", "write", "{\"p\":\"b\"}"}};
    AgentMessage result;
    result.role = Role::kToolResult;
    result.content = Value::string("out");
    result.toolCallId = "tu0";
    result.toolName = "write";
    const auto chunks = collect(
        create_anthropic_stream_fn(
            AdapterConfig{"https://anthropic.test/v1", SecretString("k"),
                          "claude-sonnet-4-5", "anthropic"},
            fake),
        request_with({assistant, result}));
    bool saw_tool = false;
    for (const auto& chunk : chunks) {
      if (chunk.kind == AgentStreamChunk::Kind::kToolCall && chunk.name == "read" &&
          chunk.id.has_value() && *chunk.id == "tu1" &&
          chunk.arguments.has_value() && *chunk.arguments == "{\"p\":\"a\"}") {
        saw_tool = true;
      }
    }
    CHECK(saw_tool);
    const Value body = captured_body(*fake);
    const Value* messages = body.find("messages");
    CHECK(messages != nullptr && messages->is_array() && messages->size() == 2);
    if (messages != nullptr && messages->is_array() && messages->size() == 2) {
      const Value& history_assistant = (*messages->as_array())[0];
      const Value* content = history_assistant.find("content");
      CHECK(content != nullptr && content->is_array() && content->size() == 1);
      if (content != nullptr && content->is_array() && content->size() == 1) {
        const Value& block = (*content->as_array())[0];
        const Value* type = block.find("type");
        const Value* input = block.find("input");
        CHECK(type != nullptr && type->as_string() != nullptr && *type->as_string() == "tool_use");
        CHECK(input != nullptr && input->is_object());
        if (input != nullptr) {
          const Value* p = input->find("p");
          CHECK(p != nullptr && p->as_string() != nullptr && *p->as_string() == "b");
        }
      }
      const Value& history_result = (*messages->as_array())[1];
      const Value* result_content = history_result.find("content");
      CHECK(result_content != nullptr && result_content->is_array() && result_content->size() == 1);
      if (result_content != nullptr && result_content->is_array() && result_content->size() == 1) {
        const Value& block = (*result_content->as_array())[0];
        const Value* use_id = block.find("tool_use_id");
        CHECK(use_id != nullptr && use_id->as_string() != nullptr && *use_id->as_string() == "tu0");
      }
    }
  }

  // ---- adapters table: all five api keys resolve, unknown fails closed ----
  {
    for (const char* api :
         {"openai-chat", "openai-responses", "anthropic-messages",
          "google-generate", "bedrock-invoke"}) {
      CHECK(resolve_provider_adapter(api).ok());
    }
    CHECK_EQ_INT(provider_adapter_ids().size(), 5);
    const auto bad = resolve_provider_adapter("unknown-api");
    CHECK(!bad.ok());
    if (!bad.ok()) {
      CHECK(bad.error().message.find("UNKNOWN_PROVIDER_API") != std::string::npos);
    }
  }

  // ---- P10: arbitrary byte splits reassemble the same payloads ----
  {
    auto fake = fake_with_body(
        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
        "data: [DONE]\n\n");
    fake->chunk_size = 1;
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://split.test/v1", SecretString("k"), "m1", std::nullopt},
            fake),
        request_with({user_msg("hi")}));
    const auto texts = texts_of(chunks);
    CHECK_EQ_INT(texts.size(), 1);
    if (texts.size() == 1) CHECK_STREQ(texts[0], "ok");
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kDone);
  }

  // ---- P10: CRLF-only framing is not split (faithful TS quirk) ----
  {
    auto fake = fake_with_body(
        "data: {\"choices\":[{\"delta\":{\"content\":\"x\"}}]}\r\n\r\n");
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://crlf.test/v1", SecretString("k"), "m1", std::nullopt},
            fake),
        request_with({user_msg("hi")}));
    CHECK_EQ_INT(texts_of(chunks).size(), 0);
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kError);
    if (!chunks.empty()) CHECK_STREQ(chunks.back().error.code, "incomplete_stream");
  }

  // ---- EOF without terminal: incomplete_stream per adapter (terminal.spec) ----
  {
    auto fake = fake_with_body(
        "data: {\"id\":\"r1\",\"choices\":[{\"delta\":{\"content\":\"partial\"}}]}\n\n");
    const auto chunks = collect(
        create_openai_stream_fn(
            OpenAiConfig{"https://eof.test/v1", SecretString("k"), "m", std::nullopt}, fake),
        request_with({user_msg("hi")}));
    CHECK(!chunks.empty() && chunks.back().kind == AgentStreamChunk::Kind::kError);
    if (!chunks.empty()) {
      CHECK_STREQ(chunks.back().error.code, "incomplete_stream");
      CHECK(chunks.back().error.responseId.has_value() && *chunks.back().error.responseId == "r1");
    }
  }

  return zp_test::finish("adapters_spec");
}