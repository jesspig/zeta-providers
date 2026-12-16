#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "standin_server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
namespace zp_test {
namespace {
using Socket = SOCKET;
constexpr Socket kInvalidSocket = INVALID_SOCKET;
void close_socket(Socket sock) {
  if (sock != kInvalidSocket) ::closesocket(sock);
}
}  // namespace
}  // namespace zp_test
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
namespace zp_test {
namespace {
using Socket = int;
constexpr Socket kInvalidSocket = -1;
void close_socket(Socket sock) {
  if (sock != kInvalidSocket) ::close(sock);
}
}  // namespace
}  // namespace zp_test
#endif

namespace zp_test {
namespace {

// Ignore SIGPIPE process-wide exactly once (zeta-process paradigm):
// the scripted handler may write after the client cancels and
// closes; without this the test process dies with SIGPIPE (macOS
// CI) instead of observing a send error. No-op on Windows.
void ignore_sigpipe_once() {
#if !defined(_WIN32)
  static std::once_flag flag;
  std::call_once(flag, [] { ::signal(SIGPIPE, SIG_IGN); });
#endif
}

int net_send(void* ctx, const unsigned char* buf, std::size_t len) {
  const Socket sock = *static_cast<const Socket*>(ctx);
  const int sent = ::send(sock, reinterpret_cast<const char*>(buf),
                          static_cast<int>(len), 0);
  if (sent > 0) return sent;
#ifdef _WIN32
  if (::WSAGetLastError() == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
#else
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
#endif
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

int net_recv(void* ctx, unsigned char* buf, std::size_t len) {
  const Socket sock = *static_cast<const Socket*>(ctx);
  const int received =
      ::recv(sock, reinterpret_cast<char*>(buf), static_cast<int>(len), 0);
  if (received > 0) return received;
  if (received == 0) return MBEDTLS_ERR_NET_RECV_FAILED;
#ifdef _WIN32
  if (::WSAGetLastError() == WSAEWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
#else
  if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
#endif
  return MBEDTLS_ERR_NET_RECV_FAILED;
}

std::string lower_copy(std::string_view text) {
  std::string result(text);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return result;
}

std::string trim(std::string_view text) {
  const std::size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return std::string{};
  const std::size_t last = text.find_last_not_of(" \t\r\n");
  return std::string(text.substr(first, last - first + 1));
}

bool send_plain(Socket sock, std::string_view data) {
  std::size_t offset = 0;
  while (offset < data.size()) {
    const int sent = ::send(sock, data.data() + offset,
                            static_cast<int>(data.size() - offset), 0);
    if (sent <= 0) return false;
    offset += static_cast<std::size_t>(sent);
  }
  return true;
}

const char* status_text(int status) {
  switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 408: return "Request Timeout";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Error";
  }
}

}  // namespace

std::string RecordedRequest::header(std::string_view name) const {
  const std::string wanted = lower_copy(name);
  for (const auto& entry : headers) {
    if (lower_copy(entry.first) == wanted) return entry.second;
  }
  return std::string{};
}

bool RecordedRequest::has_header(std::string_view name) const {
  const std::string wanted = lower_copy(name);
  for (const auto& entry : headers) {
    if (lower_copy(entry.first) == wanted) return true;
  }
  return false;
}

struct Connection::Impl {
  Socket sock = kInvalidSocket;
  mbedtls_ssl_context* ssl = nullptr;
  bool closed = false;
};

Connection::Connection() = default;
Connection::~Connection() = default;
Connection::Connection(Connection&&) noexcept = default;
Connection& Connection::operator=(Connection&&) noexcept = default;
Connection::Connection(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

bool Connection::send_all(std::string_view data) {
  if (!impl_ || impl_->closed || impl_->sock == kInvalidSocket) return false;
  if (impl_->ssl != nullptr) {
    std::size_t offset = 0;
    while (offset < data.size()) {
      const int written = mbedtls_ssl_write(
          impl_->ssl,
          reinterpret_cast<const unsigned char*>(data.data() + offset),
          data.size() - offset);
      if (written == MBEDTLS_ERR_SSL_WANT_READ ||
          written == MBEDTLS_ERR_SSL_WANT_WRITE) {
        continue;
      }
      if (written <= 0) return false;
      offset += static_cast<std::size_t>(written);
    }
    return true;
  }
  return send_plain(impl_->sock, data);
}

bool Connection::send_in_chunks(std::string_view data, std::size_t chunk_size,
                                int delay_ms_between) {
  if (chunk_size == 0) return send_all(data);
  std::size_t offset = 0;
  while (offset < data.size()) {
    const std::size_t slice = std::min(chunk_size, data.size() - offset);
    if (!send_all(data.substr(offset, slice))) return false;
    offset += slice;
    if (offset < data.size() && delay_ms_between > 0) sleep_ms(delay_ms_between);
  }
  return true;
}

void Connection::sleep_ms(int ms) {
  if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void Connection::close() {
  if (!impl_ || impl_->closed) return;
  impl_->closed = true;
  if (impl_->ssl != nullptr) (void)mbedtls_ssl_close_notify(impl_->ssl);
  if (impl_->sock != kInvalidSocket) {
#ifdef _WIN32
    ::shutdown(impl_->sock, SD_BOTH);
#else
    ::shutdown(impl_->sock, SHUT_RDWR);
#endif
    close_socket(impl_->sock);
    impl_->sock = kInvalidSocket;
  }
}

struct StandinServer::Impl {
  explicit Impl(Handler handler_in) : handler(std::move(handler_in)) {
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
  }
  ~Impl() {
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
  }
  Handler handler;
  Socket listen_sock = kInvalidSocket;
  std::uint16_t port = 0;
  std::atomic<bool> stopping{false};
  std::thread thread;
  mutable std::mutex mutex;
  std::vector<RecordedRequest> requests;
  std::atomic<std::size_t> connections{0};
  std::atomic<std::size_t> handled{0};
  const mbedtls_x509_crt* tls_cert = nullptr;
  const mbedtls_pk_context* tls_key = nullptr;
  mbedtls_entropy_context entropy{};
  mbedtls_ctr_drbg_context drbg{};
  bool rng_ready = false;
};

namespace {

void handle_connection(StandinServer::Impl* impl, Socket client) {
  auto conn_impl = std::make_unique<Connection::Impl>();
  conn_impl->sock = client;
  int no_delay = 1;
  (void)::setsockopt(client, IPPROTO_TCP, TCP_NODELAY,
                     reinterpret_cast<const char*>(&no_delay), sizeof(no_delay));
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  const bool use_tls = impl->tls_cert != nullptr && impl->tls_key != nullptr;
  bool ssl_ready = false;
  if (use_tls) {
    mbedtls_ssl_config_init(&conf);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_conf_endpoint(&conf, MBEDTLS_SSL_IS_SERVER);
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &impl->drbg);
    // Sets the default ciphersuite/signature-algorithm presets and
    // version range for a stream server (config_init alone zeroes
    // the config, which would leave no signature algorithms).
    if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
      mbedtls_ssl_free(&ssl);
      mbedtls_ssl_config_free(&conf);
      close_socket(client);
      return;
    }
    const int own_rc = mbedtls_ssl_conf_own_cert(
        &conf, const_cast<mbedtls_x509_crt*>(impl->tls_cert),
        const_cast<mbedtls_pk_context*>(impl->tls_key));
    const int setup_rc = own_rc == 0 ? mbedtls_ssl_setup(&ssl, &conf) : -9999;
    if (own_rc != 0 || setup_rc != 0) {
      mbedtls_ssl_free(&ssl);
      mbedtls_ssl_config_free(&conf);
      close_socket(client);
      return;
    }
    mbedtls_ssl_set_bio(&ssl, &conn_impl->sock, net_send, net_recv, nullptr);
    int handshake = mbedtls_ssl_handshake(&ssl);
    while (handshake == MBEDTLS_ERR_SSL_WANT_READ ||
           handshake == MBEDTLS_ERR_SSL_WANT_WRITE) {
      handshake = mbedtls_ssl_handshake(&ssl);
    }
    if (handshake != 0) {
      mbedtls_ssl_free(&ssl);
      mbedtls_ssl_config_free(&conf);
      close_socket(client);
      return;
    }
    conn_impl->ssl = &ssl;
    ssl_ready = true;
  }

  // Capture the raw Impl pointer: conn_impl is moved into the
  // Connection object below, after which the unique_ptr is null.
  Connection::Impl* raw_impl = conn_impl.get();
  const auto read_more = [raw_impl, use_tls](std::string* buffer) {
    char chunk[4096];
    int received = 0;
    if (use_tls) {
      received = mbedtls_ssl_read(
          raw_impl->ssl, reinterpret_cast<unsigned char*>(chunk),
          sizeof(chunk));
      if (received == MBEDTLS_ERR_SSL_WANT_READ ||
          received == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return true;  // caller retries; buffer unchanged (treated as
                      // no-progress guard below via size checks)
      }
    } else {
      received = ::recv(raw_impl->sock, chunk, static_cast<int>(sizeof(chunk)), 0);
    }
    if (received <= 0) return false;
    buffer->append(chunk, static_cast<std::size_t>(received));
    return true;
  };

  Connection connection(std::move(conn_impl));
  std::string buffer;
  std::size_t header_end = std::string::npos;
  bool failed = false;
  while (header_end == std::string::npos) {
    const std::size_t before = buffer.size();
    if (!read_more(&buffer)) { failed = true; break; }
    if (buffer.size() == before) {
      // WANT_READ/WRITE spin guard: yield briefly and retry.
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (!read_more(&buffer) && buffer.size() == before) { failed = true; break; }
    }
    header_end = buffer.find("\r\n\r\n");
    if (buffer.size() > 65536) { failed = true; break; }
  }

  if (!failed) {
    RecordedRequest request;
    const std::string header_block = buffer.substr(0, header_end);
    std::size_t line_begin = 0;
    bool first_line = true;
    std::size_t content_length = 0;
    while (line_begin <= header_block.size()) {
      const std::size_t line_end = header_block.find("\r\n", line_begin);
      const std::string line = header_block.substr(
          line_begin,
          (line_end == std::string::npos ? header_block.size() : line_end) -
              line_begin);
      if (first_line) {
        first_line = false;
        const std::size_t sp1 = line.find(' ');
        const std::size_t sp2 =
            sp1 == std::string::npos ? sp1 : line.find(' ', sp1 + 1);
        if (sp1 != std::string::npos && sp2 != std::string::npos) {
          request.method = line.substr(0, sp1);
          request.target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        }
      } else if (!line.empty()) {
        const std::size_t colon = line.find(':');
        if (colon != std::string::npos) {
          std::string name = trim(std::string_view(line).substr(0, colon));
          std::string value = trim(std::string_view(line).substr(colon + 1));
          if (lower_copy(name) == "content-length") {
            content_length = static_cast<std::size_t>(std::atoi(value.c_str()));
          }
          request.headers.emplace_back(std::move(name), std::move(value));
        }
      }
      if (line_end == std::string::npos) break;
      line_begin = line_end + 2;
    }
    std::string body = buffer.substr(header_end + 4);
    while (body.size() < content_length && !failed) {
      const std::size_t before = body.size();
      if (!read_more(&body)) { failed = true; break; }
      if (body.size() == before) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
    if (!failed) {
      body.resize(content_length);
      request.body = std::move(body);
      const std::size_t attempt_index = impl->handled.fetch_add(1);
      {
        const std::lock_guard<std::mutex> lock(impl->mutex);
        impl->requests.push_back(request);
      }
      impl->handler(attempt_index, request, connection);
    }
  }

  connection.close();
  if (ssl_ready) {
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
  }
}

void serve_loop(StandinServer::Impl* impl) {
  while (!impl->stopping.load()) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(impl->listen_sock, &readable);
    struct timeval timeout {
      0, 100000
    };
#ifdef _WIN32
    const int ready = ::select(0, &readable, nullptr, nullptr, &timeout);
#else
    const int ready =
        ::select(static_cast<int>(impl->listen_sock) + 1, &readable, nullptr,
                 nullptr, &timeout);
#endif
    if (ready <= 0) continue;
    const Socket client = ::accept(impl->listen_sock, nullptr, nullptr);
    if (client == kInvalidSocket) continue;
    impl->connections.fetch_add(1);
    handle_connection(impl, client);
  }
}

}  // namespace

StandinServer::StandinServer(Handler handler)
    : impl_(std::make_unique<Impl>(std::move(handler))) {}

StandinServer::~StandinServer() { stop(); }

StandinServer::StandinServer(StandinServer&&) noexcept = default;
StandinServer& StandinServer::operator=(StandinServer&&) noexcept = default;

void StandinServer::use_tls(const void* cert, const void* key) {
  impl_->tls_cert = static_cast<const mbedtls_x509_crt*>(cert);
  impl_->tls_key = static_cast<const mbedtls_pk_context*>(key);
}

bool StandinServer::start() {
  ignore_sigpipe_once();
#ifdef _WIN32
  static std::once_flag wsa_once;
  std::call_once(wsa_once, [] {
    WSADATA data{};
    (void)::WSAStartup(MAKEWORD(2, 2), &data);
  });
#endif
  if (impl_->tls_cert != nullptr && !impl_->rng_ready) {
    const unsigned char personalization[] = "zeta-providers-standin";
    if (mbedtls_ctr_drbg_seed(&impl_->drbg, mbedtls_entropy_func, &impl_->entropy,
                              personalization,
                              sizeof(personalization) - 1) != 0) {
      return false;
    }
    impl_->rng_ready = true;
  }
  impl_->listen_sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (impl_->listen_sock == kInvalidSocket) return false;
  int enabled = 1;
  (void)::setsockopt(impl_->listen_sock, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&enabled), sizeof(enabled));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  if (::bind(impl_->listen_sock, reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)) != 0 ||
      ::listen(impl_->listen_sock, 16) != 0) {
    close_socket(impl_->listen_sock);
    impl_->listen_sock = kInvalidSocket;
    return false;
  }
  sockaddr_in bound{};
  socklen_t bound_len = sizeof(bound);
  if (::getsockname(impl_->listen_sock,
                    reinterpret_cast<sockaddr*>(&bound), &bound_len) != 0) {
    close_socket(impl_->listen_sock);
    impl_->listen_sock = kInvalidSocket;
    return false;
  }
  impl_->port = ntohs(bound.sin_port);
  impl_->stopping.store(false);
  impl_->thread = std::thread(serve_loop, impl_.get());
  return true;
}

void StandinServer::stop() {
  impl_->stopping.store(true);
  if (impl_->thread.joinable()) impl_->thread.join();
  if (impl_->listen_sock != kInvalidSocket) {
    close_socket(impl_->listen_sock);
    impl_->listen_sock = kInvalidSocket;
  }
}

std::uint16_t StandinServer::port() const { return impl_->port; }

std::string StandinServer::base_url() const {
  return "http://127.0.0.1:" + std::to_string(impl_->port);
}

std::string StandinServer::https_base_url() const {
  return "https://127.0.0.1:" + std::to_string(impl_->port);
}

std::vector<RecordedRequest> StandinServer::requests() const {
  const std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->requests;
}

std::size_t StandinServer::connection_count() const {
  return impl_->connections.load();
}

std::string sse_frame(std::uint64_t id, const std::string& data) {
  return "id: " + std::to_string(id) + "\ndata: " + data + "\n\n";
}

std::string http_ok_sse(std::string_view body) {
  std::string response = "HTTP/1.1 200 OK\r\n";
  response += "Content-Type: text/event-stream\r\n";
  response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  response += "Connection: close\r\n\r\n";
  response.append(body);
  return response;
}

std::string http_error(
    int status, std::string_view body,
    const std::vector<std::pair<std::string, std::string>>& extra_headers) {
  std::string response =
      "HTTP/1.1 " + std::to_string(status) + " " + status_text(status) + "\r\n";
  for (const auto& header : extra_headers) {
    response += header.first + ": " + header.second + "\r\n";
  }
  response += "Content-Length: " + std::to_string(body.size()) + "\r\n";
  response += "Connection: close\r\n\r\n";
  response.append(body);
  return response;
}

}  // namespace zp_test
