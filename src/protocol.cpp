#include "zeta/providers/protocol.hpp"

namespace zeta::providers {

const char* role_name(Role role) noexcept {
  switch (role) {
    case Role::kSystem: return "system";
    case Role::kUser: return "user";
    case Role::kAssistant: return "assistant";
    case Role::kTool: return "tool";
  }
  return "user";
}

std::optional<Role> role_from_name(std::string_view name) {
  if (name == "system") return Role::kSystem;
  if (name == "user") return Role::kUser;
  if (name == "assistant") return Role::kAssistant;
  if (name == "tool") return Role::kTool;
  return std::nullopt;
}

const char* event_type_name(EventType type) noexcept {
  switch (type) {
    case EventType::kMessageStart: return "message_start";
    case EventType::kTextDelta: return "text_delta";
    case EventType::kFinish: return "finish";
  }
  return "unknown";
}

}  // namespace zeta::providers