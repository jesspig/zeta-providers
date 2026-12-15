#pragma once

// Runtime-generated test PKI (EC P-256): a test CA, a server
// certificate issued by it, and a self-signed server certificate.
// Keys never leave the process and nothing is written to disk, so
// the TLS tests need no openssl and carry no key material in-tree.

#include <string>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

namespace zp_test {

class TlsFixture {
 public:
  TlsFixture();
  ~TlsFixture();
  TlsFixture(const TlsFixture&) = delete;
  TlsFixture& operator=(const TlsFixture&) = delete;

  bool generate();
  [[nodiscard]] bool ready() const { return ready_; }
  [[nodiscard]] const std::string& ca_pem() const { return ca_pem_; }
  [[nodiscard]] const mbedtls_x509_crt* server_cert() const {
    return &server_crt_;
  }
  [[nodiscard]] const mbedtls_pk_context* server_key() const {
    return &server_pk_;
  }
  [[nodiscard]] const mbedtls_x509_crt* self_signed_cert() const {
    return &self_crt_;
  }
  [[nodiscard]] const mbedtls_pk_context* self_signed_key() const {
    return &self_pk_;
  }

 private:
  bool make_key(mbedtls_pk_context* pk);
  bool write_cert(const char* subject_name, const char* issuer_name,
                  mbedtls_pk_context* subject_key,
                  mbedtls_pk_context* issuer_key, bool is_ca,
                  unsigned char serial_seed, bool with_san,
                  std::string* pem_out);
  bool parse_cert(mbedtls_x509_crt* crt, const std::string& pem);

  mbedtls_entropy_context entropy_{};
  mbedtls_ctr_drbg_context drbg_{};
  mbedtls_pk_context ca_pk_{};
  mbedtls_pk_context server_pk_{};
  mbedtls_pk_context self_pk_{};
  mbedtls_x509_crt ca_crt_{};
  mbedtls_x509_crt server_crt_{};
  mbedtls_x509_crt self_crt_{};
  std::string ca_pem_;
  bool ready_ = false;
};

}  // namespace zp_test