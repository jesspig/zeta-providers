#include "zeta/providers/adapters.hpp"

#include <algorithm>
#include <map>
#include <utility>

#include "js_value.hpp"
#include "sse_payloads.hpp"
#include "zeta/runtime/json.hpp"

namespace zeta::providers {

namespace {

using zeta::runtime::Value;

std::string trim_trailing_slashes(std::string base) {
  while (!base.empty() && base.back() == 47) base.pop_back();
  return base;
}

[[noreturn]] void throw_aborted() {
  AgentStreamError error;
  error.code = "aborted";
  error.message = "ABORTED";
  throw ProviderStreamException(std::move(error));
}

std::optional<Value> parse_payload(const std::string& payload) {
  const auto parsed = zeta::runtime::parse_json(payload);
  if (!parsed.ok()) return std::nullopt;
  return parsed.value;
}

const Value* field(const Value& object, const char* key) {
  return object.is_object() ? object.find(key) : nullptr;
}

std::optional<std::string> field_string(const Value& object, const char* key) {
  const Value* value = field(object, key);
  if (value == nullptr) return std::nullopt;
  const auto* text = value->as_string();
  if (text == nullptr) return std::nullopt;
  return *text;
}

Value object_value_or_empty(const Value* value) {
  return value != nullptr && value->is_object() ? *value : Value::object({});
}

// TS asText (openai.ts): string | array-of-parts | object text-ish.
std::string as_text(const Value& value) {
  if (const auto* text = value.as_string()) return *text;
  if (value.is_array()) {
    std::string joined;
    for (const auto& part : *value.as_array()) {
      if (const auto* part_text = part.as_string()) {
        joined += *part_text;
      } else if (part.is_object()) {
        if (const auto t = field_string(part, "text")) {
          joined += *t;
        } else if (const auto s = field_string(part, "summary")) {
          joined += *s;
        } else if (const auto th = field_string(part, "thinking")) {
          joined += *th;
        }
      }
    }
    return joined;
  }
  if (value.is_object()) {
    if (const auto t = field_string(value, "text")) return *t;
    if (const auto s = field_string(value, "summary")) return *s;
    if (const auto c = field_string(value, "content")) return *c;
  }
  return {};
}

struct Session {
  const AgentStreamRequest* request = nullptr;
  const ChunkSink* sink = nullptr;
  bool consumer_stop = false;

  bool emit(const AgentStreamChunk& chunk) const {
    const bool cont = (*sink)(chunk);
    if (!cont) {
      const_cast<Session*>(this)->consumer_stop = true;
    }
    return cont;
  }
  [[nodiscard]] bool aborted() const { return request->signal.cancelled(); }
};

struct RunState {
  HttpResponseHead head;
  bool have_head = false;
  bool terminal_yielded = false;
};

using PayloadHandler = std::function<bool(const std::string& payload)>;

bool run_fetch(const std::shared_ptr<FetchTransport>& transport,
               const FetchRequest& fetch_request, Session& session,
               RunState& state, const PayloadHandler& on_payload) {
  SsePayloadReader reader;
  FetchOutcome outcome;
  transport->perform(
      fetch_request,
      [&state](const HttpResponseHead& head) {
        state.head = head;
        state.have_head = true;
        const bool ok = head.status >= 200 && head.status < 300;
        return ok && head.body_present;
      },
      [&reader, &on_payload, &session](std::string_view bytes) {
        if (session.aborted()) return false;
        return reader.feed(bytes, [&on_payload](const std::string& payload) {
          return on_payload(payload);
        });
      },
      outcome);
  reader.finish();
  if (session.consumer_stop) return false;
  if (session.aborted()) throw_aborted();
  return true;
}

bool head_is_ok(const RunState& state) {
  return state.have_head && state.head.status >= 200 && state.head.status < 300;
}

std::string json_stringify_or_object(const Value* value) {
  if (value == nullptr || value->is_null()) return "{}";
  return detail::js_stringify(*value);
}

Value parse_arguments_or_empty(const std::string& arguments) {
  const auto parsed = zeta::runtime::parse_json(arguments);
  if (!parsed.ok()) return Value::object({});
  return std::move(*parsed.value);
}

std::string join_with_newlines(const std::vector<std::string>& parts) {
  std::string joined;
  bool first = true;
  for (const auto& part : parts) {
    if (!first) joined.push_back(10);
    first = false;
    joined += part;
  }
  return joined;
}

}  // namespace

Value to_open_ai_messages(const std::vector<AgentMessage>& messages) {
  Value::Array out;
  for (const auto& message : messages) {
    if (message.role == Role::kToolResult) {
      Value::Object entry;
      entry.emplace_back("role", Value::string("tool"));
      entry.emplace_back(
          "tool_call_id",
          Value::string(message.toolCallId.value_or("call-1")));
      entry.emplace_back(
          "content",
          Value::string(detail::content_string_or_json(message.content)));
      out.push_back(Value::object(std::move(entry)));
      continue;
    }
    if (message.role == Role::kAssistant && message.toolCalls.has_value() &&
        !message.toolCalls->empty()) {
      Value::Object entry;
      entry.emplace_back("role", Value::string("assistant"));
      const bool has_text = message.content.as_string() != nullptr &&
                            !message.content.as_string()->empty();
      entry.emplace_back(
          "content",
          has_text ? Value::string(*message.content.as_string()) : Value::null());
      Value::Array calls;
      for (const auto& call : *message.toolCalls) {
        Value::Object fn;
        fn.emplace_back("name", Value::string(call.name));
        fn.emplace_back("arguments", Value::string(call.arguments));
        Value::Object item;
        item.emplace_back("id", Value::string(call.id));
        item.emplace_back("type", Value::string("function"));
        item.emplace_back("function", Value::object(std::move(fn)));
        calls.push_back(Value::object(std::move(item)));
      }
      entry.emplace_back("tool_calls", Value::array(std::move(calls)));
      out.push_back(Value::object(std::move(entry)));
      continue;
    }
    Value::Object entry;
    entry.emplace_back("role", Value::string(role_name(message.role)));
    entry.emplace_back(
        "content",
        Value::string(detail::content_string_or_json(message.content)));
    out.push_back(Value::object(std::move(entry)));
  }
  return Value::array(std::move(out));
}

namespace {

std::string extract_reasoning(const Value& delta) {
  std::string joined;
  const auto add = [&joined](const Value* value) {
    if (value != nullptr) joined += as_text(*value);
  };
  add(field(delta, "reasoning_content"));
  add(field(delta, "reasoning"));
  add(field(delta, "thinking"));
  add(field(delta, "reasoning_details"));
  return joined;
}

}  // namespace

AgentStreamFn create_openai_stream_fn(
    OpenAiConfig config, const std::shared_ptr<FetchTransport>& transport) {
  auto stored = std::make_shared<OpenAiConfig>(std::move(config));
  return [stored, transport](const AgentStreamRequest& request,
                             const ChunkSink& sink) {
    const OpenAiConfig& config = *stored;
    Session session{&request, &sink};
    const double started_at = now_millis();
    const std::optional<std::vector<AgentToolSchema>> tools =
        config.tools.has_value() && *config.tools == false
            ? std::nullopt
            : request.tools;
    Value::Object body;
    body.emplace_back("model", Value::string(config.model));
    body.emplace_back("messages", to_open_ai_messages(request.messages));
    body.emplace_back("stream", Value::boolean(true));
    if (request.reasoningEffort.has_value()) {
      body.emplace_back("reasoning_effort",
                        Value::string(*request.reasoningEffort));
    }
    if (tools.has_value() && !tools->empty()) {
      Value::Array tool_values;
      for (const auto& schema : *tools) {
        Value::Object fn;
        fn.emplace_back("name", Value::string(schema.name));
        fn.emplace_back("description", Value::string(schema.description));
        fn.emplace_back("parameters", to_tool_parameters(schema));
        Value::Object item;
        item.emplace_back("type", Value::string("function"));
        item.emplace_back("function", Value::object(std::move(fn)));
        tool_values.push_back(Value::object(std::move(item)));
      }
      body.emplace_back("tools", Value::array(std::move(tool_values)));
      body.emplace_back("tool_choice", Value::string("auto"));
    }

    std::optional<std::string> response_id;
    std::optional<Value> usage_value;
    std::optional<std::string> finish_reason;
    bool completed = false;
    std::map<int, ToolCallRecord> tool_calls;

    const auto finish_chunk = [&]() {
      const AgentStopReason reason =
          finish_reason.has_value() && *finish_reason == "length"
              ? AgentStopReason::kLength
              : (finish_reason.has_value() && *finish_reason == "content_filter"
                     ? AgentStopReason::kError
                     : AgentStopReason::kStop);
      return done_chunk(reason,
                        usage_value.has_value() ? *usage_value : Value::null(),
                        response_id, started_at);
    };

    RunState state;
    const bool proceed = run_fetch(
        transport,
        FetchRequest{trim_trailing_slashes(config.baseUrl) + "/chat/completions",
                     "POST",
                     {{"Authorization",
                      std::string("Bearer ") + std::string(config.apiKey.view())},
                      {"Content-Type", "application/json"}},
                     detail::js_stringify(Value::object(std::move(body))),
                     &request.signal},
        session, state,
        [&](const std::string& payload) -> bool {
          if (session.aborted()) return false;
          if (payload == "[DONE]") {
            completed = true;
            for (auto& entry : tool_calls) {
              if (entry.second.name.empty()) continue;
              if (!session.emit(AgentStreamChunk::tool_call(
                      entry.second.id.empty() ? std::nullopt
                                               : std::optional<std::string>(entry.second.id),
                      entry.second.name, entry.second.arguments))) {
                return false;
              }
            }
            tool_calls.clear();
            state.terminal_yielded = true;
            (void)session.emit(finish_chunk());
            return false;
          }
          const auto parsed = parse_payload(payload);
          if (!parsed.has_value()) return true;
          if (const auto id = field_string(*parsed, "id")) response_id = id;
          if (const Value* usage_field = field(*parsed, "usage")) {
            usage_value = *usage_field;
          }
          const Value* choices = field(*parsed, "choices");
          const Value* choice = nullptr;
          if (choices != nullptr && choices->is_array() && choices->size() != 0) {
            choice = &(*choices->as_array())[0];
          }
          if (choice != nullptr) {
            if (const auto fr = field_string(*choice, "finish_reason")) {
              finish_reason = fr;
              completed = true;
            }
          }
          const Value* delta = choice != nullptr ? field(*choice, "delta") : nullptr;
          if (delta == nullptr) return true;
          const std::string reasoning = extract_reasoning(*delta);
          if (!reasoning.empty()) {
            if (!session.emit(AgentStreamChunk::reasoning(reasoning))) return false;
          }
          const Value* content = field(*delta, "content");
          if (content != nullptr && content->as_string() != nullptr &&
              !content->as_string()->empty()) {
            if (!session.emit(
                    AgentStreamChunk::text_string(*content->as_string()))) {
              return false;
            }
          } else if (content != nullptr && content->is_array()) {
            for (const auto& part : *content->as_array()) {
              if (const auto* part_text = part.as_string()) {
                if (!session.emit(AgentStreamChunk::text_string(*part_text))) {
                  return false;
                }
                continue;
              }
              const std::string part_type =
                  field_string(part, "type").value_or("");
              if (part_type == "thinking" || part_type == "reasoning") {
                std::string text = field_string(part, "thinking")
                                       .value_or(field_string(part, "text").value_or(""));
                if (!text.empty() &&
                    !session.emit(AgentStreamChunk::reasoning(text))) {
                  return false;
                }
              } else if (const auto t = field_string(part, "text")) {
                if (!t->empty() &&
                    !session.emit(AgentStreamChunk::text_string(*t))) {
                  return false;
                }
              }
            }
          }
          const Value* calls = field(*delta, "tool_calls");
          if (calls != nullptr && calls->is_array()) {
            for (const auto& call : *calls->as_array()) {
              const Value* index_value = field(call, "index");
              const int index = static_cast<int>(
                  index_value != nullptr
                      ? detail::js_number_int(*index_value)
                            .value_or(static_cast<long long>(tool_calls.size()))
                      : static_cast<long long>(tool_calls.size()));
              auto it = tool_calls.find(index);
              if (it == tool_calls.end()) {
                it = tool_calls.emplace(index, ToolCallRecord{"", "", ""}).first;
              }
              if (const auto call_id = field_string(call, "id");
                  call_id.has_value() && !call_id->empty()) {
                it->second.id = *call_id;
              }
              const Value* fn = field(call, "function");
              if (fn != nullptr) {
                if (const auto nm = field_string(*fn, "name");
                    nm.has_value() && !nm->empty()) {
                  it->second.name = *nm;
                }
                if (const auto args = field_string(*fn, "arguments")) {
                  it->second.arguments += *args;
                }
              }
            }
          }
          return true;
        });
    if (!proceed || state.terminal_yielded) return;
    if (!head_is_ok(state)) {
      AgentStreamError error = http_error(
          "openai", state.head.status, state.head.header("retry-after"));
      error.message = "OPENAI_HTTP_" + std::to_string(state.head.status);
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    if (!state.head.body_present) {
      AgentStreamError error;
      error.code = "no_body";
      error.message = "OPENAI_NO_BODY";
      error.provider = "openai";
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    for (auto& entry : tool_calls) {
      if (entry.second.name.empty()) continue;
      if (!session.emit(AgentStreamChunk::tool_call(
              entry.second.id.empty() ? std::nullopt
                                       : std::optional<std::string>(entry.second.id),
              entry.second.name, entry.second.arguments))) {
        return;
      }
    }
    tool_calls.clear();
    if (completed) {
      (void)session.emit(finish_chunk());
    } else {
      (void)session.emit(incomplete_stream_chunk("openai", response_id, started_at));
    }
  };
}


namespace {

Value to_anthropic_content(const AgentMessage& message) {
  if (message.role == Role::kToolResult) {
    Value::Object block;
    block.emplace_back("type", Value::string("tool_result"));
    block.emplace_back(
        "tool_use_id",
        Value::string(message.toolCallId.value_or("call-1")));
    block.emplace_back(
        "content",
        Value::string(detail::content_string_or_json(message.content)));
    return Value::array({Value::object(std::move(block))});
  }
  if (message.role == Role::kAssistant && message.toolCalls.has_value() &&
      !message.toolCalls->empty()) {
    Value::Array blocks;
    if (message.content.as_string() != nullptr &&
        !message.content.as_string()->empty()) {
      Value::Object text_block;
      text_block.emplace_back("type", Value::string("text"));
      text_block.emplace_back("text", Value::string(*message.content.as_string()));
      blocks.push_back(Value::object(std::move(text_block)));
    }
    for (const auto& call : *message.toolCalls) {
      Value::Object block;
      block.emplace_back("type", Value::string("tool_use"));
      block.emplace_back("id", Value::string(call.id));
      block.emplace_back("name", Value::string(call.name));
      block.emplace_back("input", parse_arguments_or_empty(call.arguments));
      blocks.push_back(Value::object(std::move(block)));
    }
    return Value::array(std::move(blocks));
  }
  return Value::string(detail::content_string_or_json(message.content));
}

}  // namespace

AgentStreamFn create_anthropic_stream_fn(
    AdapterConfig config, const std::shared_ptr<FetchTransport>& transport) {
  auto stored = std::make_shared<AdapterConfig>(std::move(config));
  return [stored, transport](const AgentStreamRequest& request,
                             const ChunkSink& sink) {
    const AdapterConfig& config = *stored;
    Session session{&request, &sink};
    const double started_at = now_millis();
    std::vector<std::string> system_parts;
    for (const auto& message : request.messages) {
      if (message.role == Role::kSystem) {
        system_parts.push_back(detail::js_string(message.content));
      }
    }
    Value::Array wire_messages;
    for (const auto& message : request.messages) {
      if (message.role == Role::kSystem) continue;
      Value::Object entry;
      entry.emplace_back(
          "role",
          Value::string(message.role == Role::kAssistant ? "assistant" : "user"));
      entry.emplace_back("content", to_anthropic_content(message));
      wire_messages.push_back(Value::object(std::move(entry)));
    }
    Value::Object body;
    body.emplace_back("model", Value::string(config.model));
    body.emplace_back("max_tokens", Value::i64(4096));
    body.emplace_back("stream", Value::boolean(true));
    body.emplace_back("system",
                      Value::string(join_with_newlines(system_parts)));
    body.emplace_back("messages", Value::array(std::move(wire_messages)));
    if (request.tools.has_value() && !request.tools->empty()) {
      Value::Array tools;
      for (const auto& schema : *request.tools) {
        Value::Object tool;
        tool.emplace_back("name", Value::string(schema.name));
        tool.emplace_back("description", Value::string(schema.description));
        if (schema.inputSchema.has_value() &&
            detail::js_object_like(*schema.inputSchema)) {
          tool.emplace_back("input_schema", *schema.inputSchema);
        } else {
          Value::Object properties;
          Value::Array required;
          for (const auto& parameter : schema.parameters) {
            Value::Object entry;
            entry.emplace_back("type", Value::string(parameter.type));
            entry.emplace_back("description", Value::string(parameter.description));
            properties.emplace_back(parameter.name, Value::object(std::move(entry)));
            if (parameter.required.value_or(false)) {
              required.push_back(Value::string(parameter.name));
            }
          }
          Value::Object input_schema;
          input_schema.emplace_back("type", Value::string("object"));
          input_schema.emplace_back("properties", Value::object(std::move(properties)));
          input_schema.emplace_back("required", Value::array(std::move(required)));
          tool.emplace_back("input_schema", Value::object(std::move(input_schema)));
        }
        tools.push_back(Value::object(std::move(tool)));
      }
      body.emplace_back("tools", Value::array(std::move(tools)));
    }

    std::optional<std::string> response_id;
    std::optional<Value> usage_value;
    std::string stop_reason = "stop";
    bool completed = false;
    struct Block {
      std::optional<std::string> id;
      std::string name;
      std::string json;
    };
    std::map<int, Block> blocks;

    RunState state;
    const bool proceed = run_fetch(
        transport,
        FetchRequest{trim_trailing_slashes(config.baseUrl) + "/messages",
                     "POST",
                     {{"x-api-key", std::string(config.apiKey.view())},
                      {"anthropic-version", "2023-06-01"},
                      {"Content-Type", "application/json"}},
                     detail::js_stringify(Value::object(std::move(body))),
                     &request.signal},
        session, state,
        [&](const std::string& payload) -> bool {
          if (session.aborted()) return false;
          const auto parsed = parse_payload(payload);
          if (!parsed.has_value()) return true;
          const std::string type = field_string(*parsed, "type").value_or("");
          if (type == "message_start") {
            const Value* message = field(*parsed, "message");
            if (message != nullptr) {
              if (const auto id = field_string(*message, "id")) response_id = id;
              if (const Value* usage = field(*message, "usage")) {
                usage_value = *usage;
              }
            }
          } else if (type == "message_delta") {
            if (const Value* usage_field = field(*parsed, "usage")) {
              if (usage_value.has_value() && usage_value->is_object() &&
                  usage_field->is_object()) {
                Value::Object merged = *usage_value->as_object();
                for (const auto& kv : *usage_field->as_object()) {
                  bool replaced = false;
                  for (auto& existing : merged) {
                    if (existing.first == kv.first) {
                      existing.second = kv.second;
                      replaced = true;
                      break;
                    }
                  }
                  if (!replaced) merged.push_back(kv);
                }
                usage_value = Value::object(std::move(merged));
              } else if (usage_field->is_object()) {
                usage_value = *usage_field;
              }
            }
            const Value* delta = field(*parsed, "delta");
            if (delta != nullptr) {
              if (const auto sr = field_string(*delta, "stop_reason")) {
                stop_reason = *sr;
              }
            }
          } else if (type == "content_block_start") {
            const Value* block_value = field(*parsed, "content_block");
            if (block_value != nullptr &&
                field_string(*block_value, "type").value_or("") == "tool_use") {
              const Value* index_value = field(*parsed, "index");
              const int index = static_cast<int>(
                  index_value != nullptr
                      ? detail::js_number_int(*index_value)
                            .value_or(static_cast<long long>(blocks.size()))
                      : static_cast<long long>(blocks.size()));
              Block block;
              block.id = field_string(*block_value, "id");
              block.name = field_string(*block_value, "name").value_or("");
              blocks[index] = std::move(block);
            }
          } else if (type == "content_block_delta") {
            const Value* delta = field(*parsed, "delta");
            if (delta != nullptr) {
              const std::string delta_type =
                  field_string(*delta, "type").value_or("");
              if (delta_type == "text_delta") {
                if (const auto text = field_string(*delta, "text")) {
                  if (!session.emit(AgentStreamChunk::text_string(*text))) {
                    return false;
                  }
                }
              } else if (delta_type == "thinking_delta") {
                if (const auto thinking = field_string(*delta, "thinking")) {
                  if (!session.emit(AgentStreamChunk::reasoning(*thinking))) {
                    return false;
                  }
                }
              } else if (delta_type == "input_json_delta") {
                if (const auto partial = field_string(*delta, "partial_json")) {
                  const Value* index_value = field(*parsed, "index");
                  const int index = static_cast<int>(
                      index_value != nullptr
                          ? detail::js_number_int(*index_value).value_or(0)
                          : 0);
                  const auto it = blocks.find(index);
                  if (it != blocks.end()) it->second.json += *partial;
                }
              }
            }
          } else if (type == "content_block_stop") {
            const Value* index_value = field(*parsed, "index");
            const int index = static_cast<int>(
                index_value != nullptr
                    ? detail::js_number_int(*index_value).value_or(0)
                    : 0);
            const auto it = blocks.find(index);
            if (it != blocks.end() && !it->second.name.empty()) {
              if (!session.emit(AgentStreamChunk::tool_call(
                      it->second.id, it->second.name, it->second.json))) {
                return false;
              }
              blocks.erase(it);
            }
          } else if (type == "error") {
            std::string code = "unknown";
            const Value* error_value = field(*parsed, "error");
            if (error_value != nullptr) {
              if (const auto err_type = field_string(*error_value, "type")) {
                code = *err_type;
              }
            }
            AgentStreamError error;
            error.code = code;
            error.message = "ANTHROPIC_ERROR " + code;
            error.provider = "anthropic";
            error.responseId = response_id;
            state.terminal_yielded = true;
            (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
            return false;
          } else if (type == "message_stop") {
            completed = true;
            const AgentStopReason reason =
                stop_reason == "max_tokens"
                    ? AgentStopReason::kLength
                    : (stop_reason == "end_turn" || stop_reason == "stop_sequence"
                           ? AgentStopReason::kStop
                           : AgentStopReason::kError);
            state.terminal_yielded = true;
            (void)session.emit(done_chunk(
                reason,
                usage_value.has_value() ? *usage_value : Value::null(),
                response_id, started_at));
            return false;
          }
          return true;
        });
    if (!proceed || state.terminal_yielded) return;
    if (!head_is_ok(state)) {
      (void)session.emit(AgentStreamChunk::error_chunk(http_error(
          config.provider, state.head.status, state.head.header("retry-after"))));
      return;
    }
    if (!state.head.body_present) {
      AgentStreamError error;
      error.code = "invalid_response";
      std::string upper = config.provider;
      for (char& ch : upper) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      }
      error.message = upper + "_NO_BODY";
      error.provider = config.provider;
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    if (completed) {
      (void)session.emit(done_chunk(
          stop_reason == "max_tokens" ? AgentStopReason::kLength
                                       : AgentStopReason::kStop,
          usage_value.has_value() ? *usage_value : Value::null(), response_id,
          started_at));
    } else {
      (void)session.emit(
          incomplete_stream_chunk("anthropic", response_id, started_at));
    }
  };
}


namespace {

Value google_response_value(const Value& content) {
  if (content.is_null()) return Value::object({});
  if (const auto* text = content.as_string()) {
    return Value::object({{"output", Value::string(*text)}});
  }
  return content;
}

Value upper_copy_value(std::string text) {
  for (char& ch : text) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return Value::string(std::move(text));
}

}  // namespace

AgentStreamFn create_google_stream_fn(
    AdapterConfig config, const std::shared_ptr<FetchTransport>& transport) {
  auto stored = std::make_shared<AdapterConfig>(std::move(config));
  return [stored, transport](const AgentStreamRequest& request,
                             const ChunkSink& sink) {
    const AdapterConfig& config = *stored;
    Session session{&request, &sink};
    const double started_at = now_millis();
    Value::Array contents;
    Value::Array pending_responses;
    const auto flush_responses = [&]() {
      if (pending_responses.empty()) return;
      Value::Object entry;
      entry.emplace_back("role", Value::string("user"));
      entry.emplace_back("parts", Value::array(std::move(pending_responses)));
      pending_responses.clear();
      contents.push_back(Value::object(std::move(entry)));
    };
    for (const auto& message : request.messages) {
      if (message.role == Role::kSystem) continue;
      if (message.role == Role::kToolResult) {
        Value::Object function_response;
        if (message.toolCallId.has_value() && !message.toolCallId->empty()) {
          function_response.emplace_back("id", Value::string(*message.toolCallId));
        }
        function_response.emplace_back(
            "name", Value::string(message.toolName.value_or("")));
        function_response.emplace_back(
            "response", google_response_value(message.content));
        Value::Object part;
        part.emplace_back("functionResponse",
                        Value::object(std::move(function_response)));
        pending_responses.push_back(Value::object(std::move(part)));
        continue;
      }
      flush_responses();
      if (message.role == Role::kAssistant && message.toolCalls.has_value() &&
          !message.toolCalls->empty()) {
        Value::Array parts;
        if (message.content.as_string() != nullptr &&
            !message.content.as_string()->empty()) {
          parts.push_back(Value::object(
              {{"text", Value::string(*message.content.as_string())}}));
        }
        for (const auto& call : *message.toolCalls) {
          Value::Object function_call;
          if (!call.id.empty()) {
            function_call.emplace_back("id", Value::string(call.id));
          }
          function_call.emplace_back("name", Value::string(call.name));
          function_call.emplace_back(
              "args", parse_arguments_or_empty(call.arguments));
          Value::Object part;
          part.emplace_back("functionCall",
                          Value::object(std::move(function_call)));
          parts.push_back(Value::object(std::move(part)));
        }
        Value::Object entry;
        entry.emplace_back("role", Value::string("model"));
        entry.emplace_back("parts", Value::array(std::move(parts)));
        contents.push_back(Value::object(std::move(entry)));
        continue;
      }
      Value::Object entry;
      entry.emplace_back(
          "role",
          Value::string(message.role == Role::kAssistant ? "model"
                                                         : role_name(message.role)));
      entry.emplace_back(
          "parts",
          Value::array({Value::object(
              {{"text",
               Value::string(detail::content_string_or_json(message.content))}})}));
      contents.push_back(Value::object(std::move(entry)));
    }
    flush_responses();

    Value::Object body;
    body.emplace_back("contents", Value::array(std::move(contents)));
    bool has_system = false;
    std::vector<std::string> system_parts;
    for (const auto& message : request.messages) {
      if (message.role == Role::kSystem) {
        has_system = true;
        system_parts.push_back(detail::content_string_or_json(message.content));
      }
    }
    if (has_system) {
      Value::Object instruction;
      instruction.emplace_back(
          "parts",
          Value::array({Value::object(
              {{"text", Value::string(join_with_newlines(system_parts))}})}));
      body.emplace_back("system_instruction", Value::object(std::move(instruction)));
    }
    if (request.tools.has_value() && !request.tools->empty()) {
      Value::Array declarations;
      for (const auto& schema : *request.tools) {
        Value::Object properties;
        Value::Array required;
        for (const auto& parameter : schema.parameters) {
          Value::Object entry;
          entry.emplace_back("type", upper_copy_value(parameter.type));
          entry.emplace_back("description", Value::string(parameter.description));
          properties.emplace_back(parameter.name, Value::object(std::move(entry)));
          if (parameter.required.value_or(false)) {
            required.push_back(Value::string(parameter.name));
          }
        }
        Value::Object parameters;
        parameters.emplace_back("type", Value::string("OBJECT"));
        parameters.emplace_back("properties", Value::object(std::move(properties)));
        parameters.emplace_back("required", Value::array(std::move(required)));
        Value::Object declaration;
        declaration.emplace_back("name", Value::string(schema.name));
        declaration.emplace_back("description", Value::string(schema.description));
        declaration.emplace_back("parameters", Value::object(std::move(parameters)));
        declarations.push_back(Value::object(std::move(declaration)));
      }
      Value::Object tools_entry;
      tools_entry.emplace_back("functionDeclarations",
                               Value::array(std::move(declarations)));
      body.emplace_back("tools", Value::array({Value::object(std::move(tools_entry))}));
    }

    std::optional<std::string> response_id;
    std::optional<Value> usage_value;
    std::optional<std::string> finish_reason;
    int call_seq = 0;
    RunState state;
    const bool proceed = run_fetch(
        transport,
        FetchRequest{trim_trailing_slashes(config.baseUrl) + "/models/" + config.model +
                         ":streamGenerateContent?alt=sse",
                     "POST",
                     {{"x-goog-api-key", std::string(config.apiKey.view())},
                      {"Content-Type", "application/json"}},
                     detail::js_stringify(Value::object(std::move(body))),
                     &request.signal},
        session, state,
        [&](const std::string& payload) -> bool {
          if (session.aborted()) return false;
          const auto parsed = parse_payload(payload);
          if (!parsed.has_value()) return true;
          if (const auto id = field_string(*parsed, "responseId")) {
            response_id = id;
          }
          if (const Value* usage_field = field(*parsed, "usageMetadata");
              usage_field != nullptr && !usage_field->is_null()) {
            usage_value = *usage_field;
          }
          const Value* candidates = field(*parsed, "candidates");
          if (candidates == nullptr || !candidates->is_array()) return true;
          for (const auto& candidate : *candidates->as_array()) {
            if (const auto fr = field_string(candidate, "finishReason")) {
              finish_reason = fr;
            }
            const Value* content = field(candidate, "content");
            const Value* parts =
                content != nullptr ? field(*content, "parts") : nullptr;
            if (parts == nullptr || !parts->is_array()) continue;
            for (const auto& part : *parts->as_array()) {
              if (const auto text = field_string(part, "text");
                  text.has_value() && !text->empty()) {
                const bool thought = field(part, "thought") != nullptr &&
                                     field(part, "thought")->as_bool().value_or(false);
                const AgentStreamChunk chunk =
                    thought ? AgentStreamChunk::reasoning(*text)
                            : AgentStreamChunk::text_string(*text);
                if (!session.emit(chunk)) return false;
              }
              const Value* function_call = field(part, "functionCall");
              if (function_call != nullptr &&
                  field(*function_call, "name") != nullptr &&
                  field(*function_call, "name")->as_string() != nullptr) {
                ++call_seq;
                const AgentStreamChunk chunk = AgentStreamChunk::tool_call(
                    std::optional<std::string>("google-call-" +
                                               std::to_string(call_seq)),
                    *field(*function_call, "name")->as_string(),
                    json_stringify_or_object(field(*function_call, "args")));
                if (!session.emit(chunk)) return false;
              }
            }
          }
          return true;
        });
    if (!proceed) return;
    if (!head_is_ok(state)) {
      (void)session.emit(AgentStreamChunk::error_chunk(http_error(
          config.provider, state.head.status, state.head.header("retry-after"))));
      return;
    }
    if (!state.head.body_present) {
      AgentStreamError error;
      error.code = "invalid_response";
      std::string upper = config.provider;
      for (char& ch : upper) {
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      }
      error.message = upper + "_NO_BODY";
      error.provider = config.provider;
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    if (!finish_reason.has_value()) {
      (void)session.emit(
          incomplete_stream_chunk("google", response_id, started_at));
    } else {
      const AgentStopReason reason =
          *finish_reason == "MAX_TOKENS" ? AgentStopReason::kLength
          : *finish_reason == "STOP"     ? AgentStopReason::kStop
                                           : AgentStopReason::kError;
      (void)session.emit(done_chunk(
          reason,
          usage_value.has_value() ? *usage_value : Value::null(), response_id,
          started_at));
    }
  };
}

namespace {

Value to_responses_input(const std::vector<AgentMessage>& messages) {
  Value::Array input;
  for (const auto& message : messages) {
    if (message.role == Role::kSystem) continue;
    if (message.role == Role::kToolResult) {
      Value::Object entry;
      entry.emplace_back("type", Value::string("function_call_output"));
      entry.emplace_back(
          "call_id",
          Value::string(message.toolCallId.value_or("call-1")));
      entry.emplace_back(
          "output",
          Value::string(detail::content_string_or_json(message.content)));
      input.push_back(Value::object(std::move(entry)));
      continue;
    }
    if (message.role == Role::kAssistant && message.toolCalls.has_value() &&
        !message.toolCalls->empty()) {
      if (message.content.as_string() != nullptr &&
          !message.content.as_string()->empty()) {
        Value::Object entry;
        entry.emplace_back("role", Value::string("assistant"));
        entry.emplace_back(
            "content",
            Value::array({Value::object(
                {{"type", Value::string("output_text")},
                 {"text", Value::string(*message.content.as_string())}})}));
        input.push_back(Value::object(std::move(entry)));
      }
      for (const auto& call : *message.toolCalls) {
        Value::Object entry;
        entry.emplace_back("type", Value::string("function_call"));
        entry.emplace_back("call_id", Value::string(call.id));
        entry.emplace_back("name", Value::string(call.name));
        entry.emplace_back("arguments", Value::string(call.arguments));
        input.push_back(Value::object(std::move(entry)));
      }
      continue;
    }
    Value::Object entry;
    entry.emplace_back("role", Value::string(role_name(message.role)));
    entry.emplace_back(
        "content",
        Value::array({Value::object(
            {{"type",
             Value::string(message.role == Role::kAssistant ? "output_text"
                                                         : "input_text")},
             {"text",
              Value::string(detail::content_string_or_json(message.content))}})}));
    input.push_back(Value::object(std::move(entry)));
  }
  return Value::array(std::move(input));
}

}  // namespace

AgentStreamFn create_openai_responses_stream_fn(
    OpenAiResponsesConfig config,
    const std::shared_ptr<FetchTransport>& transport) {
  auto stored = std::make_shared<OpenAiResponsesConfig>(std::move(config));
  return [stored, transport](const AgentStreamRequest& request,
                             const ChunkSink& sink) {
    const OpenAiResponsesConfig& config = *stored;
    Session session{&request, &sink};
    const double started_at = now_millis();
    std::vector<std::string> instruction_parts;
    for (const auto& message : request.messages) {
      if (message.role == Role::kSystem) {
        instruction_parts.push_back(detail::content_string_or_json(message.content));
      }
    }
    const std::string instructions = join_with_newlines(instruction_parts);
    Value::Object body;
    body.emplace_back("model", Value::string(config.model));
    body.emplace_back("input", to_responses_input(request.messages));
    body.emplace_back("stream", Value::boolean(true));
    if (!instructions.empty()) {
      body.emplace_back("instructions", Value::string(instructions));
    }
    if (request.reasoningEffort.has_value()) {
      body.emplace_back(
          "reasoning",
          Value::object({{"effort", Value::string(*request.reasoningEffort)}}));
    }
    if (request.tools.has_value() && !request.tools->empty()) {
      Value::Array tools;
      for (const auto& schema : *request.tools) {
        Value::Object tool;
        tool.emplace_back("type", Value::string("function"));
        tool.emplace_back("name", Value::string(schema.name));
        tool.emplace_back("description", Value::string(schema.description));
        tool.emplace_back("parameters", to_tool_parameters(schema));
        tools.push_back(Value::object(std::move(tool)));
      }
      body.emplace_back("tools", Value::array(std::move(tools)));
    }

    struct Slot {
      std::string call_id;
      std::string name;
      std::string args;
    };
    std::map<int, Slot> slots;
    std::vector<int> slot_order;
    std::vector<AgentStreamChunk> pending_calls;
    bool completed = false;

    RunState state;
    const bool proceed = run_fetch(
        transport,
        FetchRequest{trim_trailing_slashes(config.baseUrl) + "/responses",
                     "POST",
                     {{"Authorization",
                      std::string("Bearer ") + std::string(config.apiKey.view())},
                      {"Content-Type", "application/json"}},
                     detail::js_stringify(Value::object(std::move(body))),
                     &request.signal},
        session, state,
        [&](const std::string& payload) -> bool {
          if (session.aborted()) return false;
          if (payload == "[DONE]") return true;
          const auto parsed = parse_payload(payload);
          if (!parsed.has_value()) return true;
          const std::string type = field_string(*parsed, "type").value_or("");
          const Value* output_index_value = field(*parsed, "output_index");
          const int output_index = static_cast<int>(
              output_index_value != nullptr
                  ? detail::js_number_int(*output_index_value).value_or(0)
                  : 0);
          if (type == "response.output_item.added") {
            const Value* item = field(*parsed, "item");
            if (item != nullptr &&
                field_string(*item, "type").value_or("") == "function_call") {
              const int index =
                  field(*parsed, "output_index") != nullptr
                      ? output_index
                      : static_cast<int>(slots.size());
              Slot slot;
              slot.call_id = field_string(*item, "call_id")
                                 .value_or(field_string(*item, "id").value_or("call-1"));
              slot.name = field_string(*item, "name").value_or("");
              slot.args = field_string(*item, "arguments").value_or("");
              if (slots.find(index) == slots.end()) slot_order.push_back(index);
              slots[index] = std::move(slot);
            }
          } else if (type == "response.reasoning_summary_text.delta" ||
                     type == "response.reasoning_text.delta") {
            if (const auto delta = field_string(*parsed, "delta");
                delta.has_value() && !delta->empty()) {
              if (!session.emit(AgentStreamChunk::reasoning(*delta))) return false;
            }
          } else if (type == "response.output_text.delta") {
            if (const auto delta = field_string(*parsed, "delta");
                delta.has_value() && !delta->empty()) {
              if (!session.emit(AgentStreamChunk::text_string(*delta))) return false;
            }
          } else if (type == "response.function_call_arguments.delta") {
            const auto it = slots.find(output_index);
            if (it != slots.end()) {
              if (const auto delta = field_string(*parsed, "delta")) {
                it->second.args += *delta;
              }
            }
          } else if (type == "response.function_call_arguments.done") {
            const auto it = slots.find(output_index);
            if (it != slots.end()) {
              if (const auto args = field_string(*parsed, "arguments")) {
                it->second.args = *args;
              }
            }
          } else if (type == "response.output_item.done") {
            const auto it = slots.find(output_index);
            if (it != slots.end()) {
              const Value* item = field(*parsed, "item");
              const auto args = item != nullptr ? field_string(*item, "arguments")
                                                : std::nullopt;
              pending_calls.push_back(AgentStreamChunk::tool_call(
                  it->second.call_id, it->second.name,
                  std::optional<std::string>(
                      args.has_value() && !args->empty() ? *args : it->second.args)));
              slots.erase(it);
              slot_order.erase(
                  std::remove(slot_order.begin(), slot_order.end(), output_index),
                  slot_order.end());
            }
          } else if (type == "response.completed") {
            completed = true;
            for (const auto& call : pending_calls) {
              if (!session.emit(call)) return false;
            }
            pending_calls.clear();
            std::vector<int> remaining = slot_order;
            for (const int index : remaining) {
              const auto it = slots.find(index);
              if (it == slots.end() || it->second.name.empty()) continue;
              if (!session.emit(AgentStreamChunk::tool_call(
                      it->second.call_id, it->second.name, it->second.args))) {
                return false;
              }
            }
            const Value* response = field(*parsed, "response");
            const Value usage = response != nullptr
                                    ? object_value_or_empty(field(*response, "usage"))
                                    : Value::object({});
            const auto response_id =
                response != nullptr ? field_string(*response, "id") : std::nullopt;
            state.terminal_yielded = true;
            (void)session.emit(
                done_chunk(AgentStopReason::kStop, usage, response_id, started_at));
            return false;
          } else if (type == "response.incomplete") {
            const Value* response = field(*parsed, "response");
            const Value usage = response != nullptr
                                    ? object_value_or_empty(field(*response, "usage"))
                                    : Value::object({});
            const auto response_id =
                response != nullptr ? field_string(*response, "id") : std::nullopt;
            state.terminal_yielded = true;
            (void)session.emit(done_chunk(AgentStopReason::kLength, usage,
                                          response_id, started_at));
            return false;
          } else if (type == "error") {
            const std::string code =
                field_string(*parsed, "code").value_or("unknown");
            AgentStreamError error;
            error.code = code;
            error.message = "OPENAI_RESPONSES_ERROR " + code;
            error.provider = "openai-responses";
            state.terminal_yielded = true;
            (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
            return false;
          } else if (type == "response.failed") {
            const Value* response = field(*parsed, "response");
            const Value* response_error =
                response != nullptr ? field(*response, "error") : nullptr;
            const std::string code =
                response_error != nullptr
                    ? field_string(*response_error, "code").value_or("unknown")
                    : std::string("unknown");
            AgentStreamError error;
            error.code = code;
            error.message = "OPENAI_RESPONSES_FAILED " + code;
            error.provider = "openai-responses";
            error.responseId =
                response != nullptr ? field_string(*response, "id") : std::nullopt;
            state.terminal_yielded = true;
            (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
            return false;
          }
          return true;
        });
    if (!proceed || state.terminal_yielded) return;
    if (!head_is_ok(state)) {
      AgentStreamError error = http_error(
          "openai-responses", state.head.status, state.head.header("retry-after"));
      error.message =
          "OPENAI_RESPONSES_HTTP_" + std::to_string(state.head.status);
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    if (!state.head.body_present) {
      AgentStreamError error;
      error.code = "no_body";
      error.message = "OPENAI_RESPONSES_NO_BODY";
      error.provider = "openai-responses";
      (void)session.emit(AgentStreamChunk::error_chunk(std::move(error)));
      return;
    }
    if (!completed) {
      (void)session.emit(
          incomplete_stream_chunk("openai-responses", std::nullopt, started_at));
    }
  };
}

const std::vector<std::string>& provider_adapter_ids() {
  static const std::vector<std::string> ids = {
      "openai-chat", "bedrock-invoke", "openai-responses",
      "anthropic-messages", "google-generate"};
  return ids;
}

Result<AdapterFactory> resolve_provider_adapter(const std::string& api) {
  if (api == "openai-chat" || api == "bedrock-invoke") {
    return Result<AdapterFactory>(
        [](AdapterConfig config,
           const std::shared_ptr<FetchTransport>& transport) {
          return create_openai_stream_fn(
              OpenAiConfig{config.baseUrl,
                           SecretString(std::string(config.apiKey.view())),
                           config.model, std::nullopt},
              transport);
        });
  }
  if (api == "openai-responses") {
    return Result<AdapterFactory>(
        [](AdapterConfig config,
           const std::shared_ptr<FetchTransport>& transport) {
          return create_openai_responses_stream_fn(
              OpenAiResponsesConfig{config.baseUrl,
                                   SecretString(std::string(config.apiKey.view())),
                                   config.model},
              transport);
        });
  }
  if (api == "anthropic-messages") {
    return Result<AdapterFactory>(
        [](AdapterConfig config,
           const std::shared_ptr<FetchTransport>& transport) {
          return create_anthropic_stream_fn(std::move(config), transport);
        });
  }
  if (api == "google-generate") {
    return Result<AdapterFactory>(
        [](AdapterConfig config,
           const std::shared_ptr<FetchTransport>& transport) {
          return create_google_stream_fn(std::move(config), transport);
        });
  }
  AgentStreamError error;
  error.code = "UNKNOWN_PROVIDER_API";
  error.message = "UNKNOWN_PROVIDER_API: " + api;
  return Result<AdapterFactory>(std::move(error));
}

}  // namespace zeta::providers