#pragma once

// Image helpers (TS image.ts, P9): base64/url encoding, remote byte
// fetch and the user text+image_url message shape.

#include <optional>
#include <string>

#include "zeta/providers/error.hpp"
#include "zeta/providers/fetch.hpp"
#include "zeta/runtime/value.hpp"

namespace zeta::providers {

struct ImageSource {
  std::optional<std::string> data;
  std::optional<std::string> url;
  std::string mimeType;
};

struct EncodedImage {
  std::string dataUrl;
  std::string mimeType;
};

// IMAGE_SOURCE_REQUIRED when neither data nor url is a non-empty string.
Result<EncodedImage> encode_image(const ImageSource& source);

// Remote fetch requires url; IMAGE_HTTP_<status> on non-2xx.
Result<std::string> fetch_image_bytes(const ImageSource& source,
                                      FetchTransport& transport);

// {role:"user", content:[{type:"text",text},{type:"image_url",image_url:{url}}]}
Result<zeta::runtime::Value> image_message(const std::string& text,
                                           const ImageSource& source);

}  // namespace zeta::providers
