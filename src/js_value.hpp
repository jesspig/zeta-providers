#pragma once

// JavaScript conversion semantics needed by faithful adapter ports:
// JSON.stringify (via runtime serializer), String(value), and the
// typeof-based number/object predicates the TS adapters rely on.

#include <cmath>
#include <optional>
#include <string>

#include "zeta/runtime/json.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers::detail {

inline std::string js_stringify(const zeta::runtime::Value& value) {
  const auto serialized = zeta::runtime::serialize_json(value);
  if (!serialized.ok()) return std::string{};
  return std::move(*serialized.text);
}

// JS typeof value === "number" narrowed to a usable integer key.
inline std::optional<long long> js_number_int(const zeta::runtime::Value& value) {
  if (const auto v = value.as_i64()) return *v;
  if (const auto v = value.as_u64()) return static_cast<long long>(*v);
  if (const auto v = value.as_f64()) {
    if (std::isfinite(*v)) return static_cast<long long>(*v);
  }
  return std::nullopt;
}

// JS typeof value === "object" && value !== null (arrays included).
inline bool js_object_like(const zeta::runtime::Value& value) {
  return value.is_object() || value.is_array();
}

inline std::string js_string(const zeta::runtime::Value& value) {
  using zeta::runtime::ValueType;
  switch (value.type()) {
    case ValueType::Null:
      return "null";
    case ValueType::Bool:
      return value.as_bool().value_or(false) ? "true" : "false";
    case ValueType::I64:
      return std::to_string(value.as_i64().value_or(0));
    case ValueType::U64:
      return std::to_string(value.as_u64().value_or(0));
    case ValueType::F64: {
      const double number = value.as_f64().value_or(0.0);
      if (std::isfinite(number) && number == std::trunc(number) &&
          std::abs(number) < 1.0e15) {
        return std::to_string(static_cast<long long>(number));
      }
      const auto serialized = zeta::runtime::serialize_json(value);
      return serialized.ok() ? std::move(*serialized.text) : std::string{};
    }
    case ValueType::String:
      return *value.as_string();
    case ValueType::Bytes:
      return js_stringify(value);
    case ValueType::Array: {
      std::string joined;
      bool first = true;
      for (const auto& element : *value.as_array()) {
        if (!first) joined.push_back(44);
        first = false;
        if (!element.is_null()) joined += js_string(element);
      }
      return joined;
    }
    case ValueType::Object:
      return "[object Object]";
  }
  return std::string{};
}

inline std::string content_string_or_json(const zeta::runtime::Value& value) {
  if (const auto* text = value.as_string()) return *text;
  return js_stringify(value);
}

}  // namespace zeta::providers::detail
