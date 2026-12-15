#pragma once

// Local stand-in HTTP/SSE server for tests: a loopback listener that
// records every request and dispatches it to a scripted handler, so
// scenarios (ordering, chunking, disconnect resume, rate limiting,
// cancellation) run against the real transport with no external
// service and no credentials.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zp_test {

struct RecordedRequest {
  std::string method;
  std::string target;
  std::vector<std::pair<std::string, std::string>> headers;
  std::string body;

  // Case-insensitive lookup; empty string when absent.
  [[nodiscard]] std::string header(std::string_view name) const;
  [[nodiscard]] bool has_header(std::string_view name) const;
};

class Connection {
 public:
  Connection();
  ~Connection();
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;
  Connection(Connection&&) noexcept;
  Connection& operator=(Connection&&) noexcept;

  bool send_all(std::string_view data);
  bool send_in_chunks(std::string_view data, std::size_t chunk_size,
                      int delay_ms_between);
  void sleep_ms(int ms);
  void close();

  // The Impl type stays opaque (defined in the .cpp); this
  // constructor exists for the server implementation.
  struct Impl;
  explicit Connection(std::unique_ptr<Impl> impl);

 private:
  friend class StandinServer;
  std::unique_ptr<Impl> impl_;
};

class StandinServer {
 public:
  // attempt_index counts requests that reached the handler,
  // starting at 0. Connections that fail TLS handshake never
  // reach the handler.
  using Handler = std::function<void(std::size_t attempt_index,
                                   const RecordedRequest& request,
                                   Connection& connection)>;

  explicit StandinServer(Handler handler);
  ~StandinServer();
  StandinServer(const StandinServer&) = delete;
  StandinServer& operator=(const StandinServer&) = delete;
  StandinServer(StandinServer&&) noexcept;
  StandinServer& operator=(StandinServer&&) noexcept;

  // Serve TLS from the start. cert/key are mbedTLS objects
  // (mbedtls_x509_crt / mbedtls_pk_context) that must outlive the
  // server.
  void use_tls(const void* cert, const void* key);

  bool start();
  void stop();

  [[nodiscard]] std::uint16_t port() const;
  [[nodiscard]] std::string base_url() const;
  [[nodiscard]] std::string https_base_url() const;
  [[nodiscard]] std::vector<RecordedRequest> requests() const;
  [[nodiscard]] std::size_t connection_count() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

std::string sse_frame(std::uint64_t id, const std::string& data);
std::string http_ok_sse(std::string_view body);
std::string http_error(
    int status, std::string_view body,
    const std::vector<std::pair<std::string, std::string>>& extra_headers);

}  // namespace zp_test