#include "zeta/providers/catalog.hpp"

namespace zeta::providers {

const std::vector<ProviderInfo>& catalog_providers() {
  static const std::vector<ProviderInfo> providers = {
      {"openai", "OpenAI", "https://api.openai.com/v1", "openai-chat"},
      {"openai-responses", "OpenAI Responses", "https://api.openai.com/v1",
       "openai-responses"},
      {"anthropic", "Anthropic", "https://api.anthropic.com/v1",
       "anthropic-messages"},
      {"google", "Google", "https://generativelanguage.googleapis.com/v1beta",
       "google-generate"},
      {"bedrock", "AWS Bedrock",
       "https://bedrock-runtime.us-east-1.amazonaws.com", "bedrock-invoke"},
      {"openrouter", "OpenRouter", "https://openrouter.ai/api/v1", "openai-chat"},
      {"groq", "Groq", "https://api.groq.com/openai/v1", "openai-chat"},
      {"deepseek", "DeepSeek", "https://api.deepseek.com/v1", "openai-chat"},
  };
  return providers;
}

const std::vector<Model>& catalog_models() {
  static const std::vector<Model> models = {
      {"openai/gpt-4o", "openai", "gpt-4o", {}, 128000, 16384,
       {"text", "image"}, "openai-chat"},
      {"openai/gpt-4o-mini", "openai", "gpt-4o-mini", {"mini"}, 128000, 16384,
       {"text", "image"}, "openai-chat"},
      {"openai-responses/gpt-4o", "openai-responses", "gpt-4o", {"responses"},
       128000, 16384, {"text", "image"}, "openai-responses"},
      {"openai-responses/gpt-4o-mini", "openai-responses", "gpt-4o-mini",
       {"responses-mini"}, 128000, 16384, {"text", "image"}, "openai-responses"},
      {"anthropic/claude-sonnet-4-5", "anthropic", "claude-sonnet-4-5",
       {"sonnet"}, 200000, 16384, {"text", "image"}, "anthropic-messages"},
      {"anthropic/claude-opus-4-1", "anthropic", "claude-opus-4-1", {"opus"},
       200000, 16384, {"text", "image"}, "anthropic-messages"},
      {"google/gemini-2.5-pro", "google", "gemini-2.5-pro", {"pro"}, 1048576,
       65536, {"text", "image"}, "google-generate"},
      {"google/gemini-2.5-flash", "google", "gemini-2.5-flash", {"flash"},
       1048576, 65536, {"text", "image"}, "google-generate"},
      {"bedrock/anthropic.claude-3-5-sonnet", "bedrock",
       "anthropic.claude-3-5-sonnet", {"bedrock-sonnet"}, 200000, 8192,
       {"text", "image"}, "bedrock-invoke"},
      {"bedrock/amazon.nova-pro-v1:0", "bedrock", "amazon.nova-pro-v1:0",
       {"nova"}, 300000, 5120, {"text", "image"}, "bedrock-invoke"},
      {"openrouter/auto", "openrouter", "openrouter/auto", {"or-auto"}, 200000,
       16384, {"text"}, "openai-chat"},
      {"openrouter/deepseek/deepseek-r1", "openrouter", "deepseek/deepseek-r1",
       {"or-r1"}, 128000, 16384, {"text"}, "openai-chat"},
      {"groq/llama-3.3-70b-versatile", "groq", "llama-3.3-70b-versatile",
       {"llama"}, 131072, 32768, {"text"}, "openai-chat"},
      {"groq/mixtral-8x7b-32768", "groq", "mixtral-8x7b-32768", {"mixtral"},
       131072, 8192, {"text"}, "openai-chat"},
      {"deepseek/deepseek-chat", "deepseek", "deepseek-chat", {"chat"}, 65536,
       8192, {"text"}, "openai-chat"},
      {"deepseek/deepseek-reasoner", "deepseek", "deepseek-reasoner", {"r1"},
       65536, 8192, {"text"}, "openai-chat"},
  };
  return models;
}

}  // namespace zeta::providers