#include "fake_transport.hpp"
#include "test_util.hpp"
#include "zeta/providers/image.hpp"

#include <string>

namespace {

using namespace zeta::providers;

}  // namespace

int main() {
  // image.ts encodeImage: base64 data, url passthrough, else error.
  {
    ImageSource data;
    data.data = std::string("AAAA");
    data.mimeType = "image/png";
    const auto encoded = encode_image(data);
    CHECK(encoded.ok());
    if (encoded.ok()) {
      CHECK_STREQ(encoded.value().dataUrl,
                  "data:image/png;base64,AAAA");
      CHECK_STREQ(encoded.value().mimeType, "image/png");
    }
    ImageSource url;
    url.url = std::string("https://img.test/a.png");
    url.mimeType = "image/png";
    const auto passthrough = encode_image(url);
    CHECK(passthrough.ok());
    if (passthrough.ok()) {
      CHECK_STREQ(passthrough.value().dataUrl,
                  "https://img.test/a.png");
    }
    const auto missing = encode_image(ImageSource{});
    CHECK(!missing.ok());
    CHECK(missing.error().message.find("IMAGE_SOURCE_REQUIRED") !=
          std::string::npos);
  }

  // image.ts fetchImageBytes: url required, status surfaced, bytes kept.
  {
    zp_test::FakeTransport fake;
    fake.body = "BYTES";
    ImageSource source;
    source.url = std::string("https://img.test/a.bin");
    const auto result = fetch_image_bytes(source, fake);
    CHECK(result.ok());
    if (result.ok()) CHECK_STREQ(result.value(), "BYTES");
    CHECK_STREQ(fake.captured.url, "https://img.test/a.bin");
    CHECK_STREQ(fake.captured.method, "GET");
    fake.status = 404;
    const auto failed = fetch_image_bytes(source, fake);
    CHECK(!failed.ok());
    CHECK_STREQ(failed.error().code, "IMAGE_HTTP_404");
    ImageSource no_url;
    const auto rejected = fetch_image_bytes(no_url, fake);
    CHECK(!rejected.ok());
    CHECK(rejected.error().message.find("远程抓取须提供 url") !=
          std::string::npos);
  }

  // image.ts imageMessage: user text + image_url parts.
  {
    ImageSource source;
    source.data = std::string("BBBB");
    source.mimeType = "image/jpeg";
    const auto message = image_message("look", source);
    CHECK(message.ok());
    if (message.ok()) {
      const auto& value = message.value();
      const auto* role = value.find("role");
      CHECK(role != nullptr && role->as_string() != nullptr &&
            *role->as_string() == "user");
      const auto* content = value.find("content");
      CHECK(content != nullptr && content->is_array() &&
            content->size() == 2);
      if (content != nullptr && content->is_array() &&
          content->size() == 2) {
        const auto& image_part = (*content->as_array())[1];
        const auto* image_url = image_part.find("image_url");
        CHECK(image_url != nullptr);
        if (image_url != nullptr) {
          const auto* url = image_url->find("url");
          CHECK(url != nullptr && url->as_string() != nullptr &&
                *url->as_string() == "data:image/jpeg;base64,BBBB");
        }
      }
    }
  }

  return zp_test::finish("image_spec");
}
