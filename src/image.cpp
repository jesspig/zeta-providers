#include "zeta/providers/image.hpp"

namespace zeta::providers {

namespace {

AgentStreamError make_error(std::string code, std::string message) {
  AgentStreamError error;
  error.code = std::move(code);
  error.message = std::move(message);
  return error;
}

}  // namespace

Result<EncodedImage> encode_image(const ImageSource& source) {
  if (source.data.has_value() && !source.data->empty()) {
    return Result<EncodedImage>(EncodedImage{
        "data:" + source.mimeType + ";base64," + *source.data,
        source.mimeType});
  }
  if (source.url.has_value() && !source.url->empty()) {
    return Result<EncodedImage>(EncodedImage{*source.url, source.mimeType});
  }
  return Result<EncodedImage>(make_error(
      "IMAGE_SOURCE_REQUIRED",
      "IMAGE_SOURCE_REQUIRED: 图片须提供 data(base64) 或 url"));
}

Result<std::string> fetch_image_bytes(const ImageSource& source,
                                      FetchTransport& transport) {
  if (!source.url.has_value() || source.url->empty()) {
    return Result<std::string>(make_error(
        "IMAGE_SOURCE_REQUIRED",
        "IMAGE_SOURCE_REQUIRED: 远程抓取须提供 url"));
  }
  FetchRequest request;
  request.url = *source.url;
  request.method = "GET";
  const Result<CollectedResponse> response = perform_collect(transport, request);
  if (!response.ok()) return Result<std::string>(response.error());
  const int status = response.value().head.status;
  if (status < 200 || status >= 300) {
    const std::string code = "IMAGE_HTTP_" + std::to_string(status);
    return Result<std::string>(make_error(code, code));
  }
  return Result<std::string>(response.value().body);
}

Result<zeta::runtime::Value> image_message(const std::string& text,
                                           const ImageSource& source) {
  Result<EncodedImage> encoded = encode_image(source);
  if (!encoded.ok()) {
    return Result<zeta::runtime::Value>(encoded.error());
  }
  using zeta::runtime::Value;
  Value::Array content;
  content.push_back(Value::object({{"type", Value::string("text")},
                                   {"text", Value::string(text)}}));
  content.push_back(Value::object(
      {{"type", Value::string("image_url")},
       {"image_url",
        Value::object({{"url", Value::string(std::move(encoded.value().dataUrl))}})}}));
  return Result<zeta::runtime::Value>(Value::object(
      {{"role", Value::string("user")},
       {"content", Value::array(std::move(content))}}));
}

}  // namespace zeta::providers
