#include "tls_fixture.hpp"

#include <cstring>
#include <vector>

#include <mbedtls/ecp.h>
#include <mbedtls/md.h>

namespace zp_test {
namespace {

constexpr const char* kCaName = "CN=Zeta Test CA,O=zeta-providers-test";
constexpr const char* kServerName = "CN=localhost,O=zeta-providers-test";

// DER SubjectAltName value: SEQUENCE OF dNSName localhost,
// iPAddress 127.0.0.1, dNSName 127.0.0.1.
std::vector<unsigned char> build_san_extension_value() {
  std::vector<unsigned char> entries;
  const auto append_dns = [&entries](const char* name) {
    const std::size_t len = std::strlen(name);
    entries.push_back(0x82);
    entries.push_back(static_cast<unsigned char>(len));
    entries.insert(entries.end(), name, name + len);
  };
  append_dns("localhost");
  entries.push_back(0x87);
  entries.push_back(4);
  entries.push_back(127);
  entries.push_back(0);
  entries.push_back(0);
  entries.push_back(1);
  append_dns("127.0.0.1");
  std::vector<unsigned char> sequence;
  sequence.push_back(0x30);
  sequence.push_back(static_cast<unsigned char>(entries.size()));
  sequence.insert(sequence.end(), entries.begin(), entries.end());
  return sequence;
}
const unsigned char kSanOid[] = {0x55, 0x1D, 0x11};  // 2.5.29.17 subjectAltName

}  // namespace

TlsFixture::TlsFixture() {
  mbedtls_entropy_init(&entropy_);
  mbedtls_ctr_drbg_init(&drbg_);
  mbedtls_pk_init(&ca_pk_);
  mbedtls_pk_init(&server_pk_);
  mbedtls_pk_init(&self_pk_);
  mbedtls_x509_crt_init(&ca_crt_);
  mbedtls_x509_crt_init(&server_crt_);
  mbedtls_x509_crt_init(&self_crt_);
}

TlsFixture::~TlsFixture() {
  mbedtls_x509_crt_free(&ca_crt_);
  mbedtls_x509_crt_free(&server_crt_);
  mbedtls_x509_crt_free(&self_crt_);
  mbedtls_pk_free(&ca_pk_);
  mbedtls_pk_free(&server_pk_);
  mbedtls_pk_free(&self_pk_);
  mbedtls_ctr_drbg_free(&drbg_);
  mbedtls_entropy_free(&entropy_);
}

bool TlsFixture::make_key(mbedtls_pk_context* pk) {
  if (mbedtls_pk_setup(pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
    return false;
  }
  return mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(*pk),
                            mbedtls_ctr_drbg_random, &drbg_) == 0;
}

bool TlsFixture::parse_cert(mbedtls_x509_crt* crt, const std::string& pem) {
  return mbedtls_x509_crt_parse(crt,
                                reinterpret_cast<const unsigned char*>(pem.data()),
                                pem.size() + 1) == 0;
}

bool TlsFixture::write_cert(const char* subject_name, const char* issuer_name,
                            mbedtls_pk_context* subject_key,
                            mbedtls_pk_context* issuer_key, bool is_ca,
                            unsigned char serial_seed, bool with_san,
                            std::string* pem_out) {
  mbedtls_x509write_cert cert;
  mbedtls_x509write_crt_init(&cert);
  bool ok = false;
  unsigned char serial[] = {0x37, serial_seed, 0x11, 0x22,
                            0x33, 0x44, 0x55, 0x66};
  mbedtls_x509write_crt_set_version(&cert, MBEDTLS_X509_CRT_VERSION_3);
  ok = true;
  ok = ok && mbedtls_x509write_crt_set_serial_raw(&cert, serial, sizeof(serial)) == 0;
  ok = ok && mbedtls_x509write_crt_set_validity(&cert, "20250101000000",
                                                "20350101000000") == 0;
  ok = ok && mbedtls_x509write_crt_set_issuer_name(&cert, issuer_name) == 0;
  ok = ok && mbedtls_x509write_crt_set_subject_name(&cert, subject_name) == 0;
  mbedtls_x509write_crt_set_subject_key(&cert, subject_key);
  mbedtls_x509write_crt_set_issuer_key(&cert, issuer_key);
  mbedtls_x509write_crt_set_md_alg(&cert, MBEDTLS_MD_SHA256);
  ok = ok && mbedtls_x509write_crt_set_basic_constraints(
                   &cert, is_ca ? 1 : 0, is_ca ? 0 : -1) == 0;
  const unsigned int key_usage =
      is_ca ? (MBEDTLS_X509_KU_KEY_CERT_SIGN | MBEDTLS_X509_KU_CRL_SIGN)
            : (MBEDTLS_X509_KU_DIGITAL_SIGNATURE |
               MBEDTLS_X509_KU_KEY_ENCIPHERMENT);
  ok = ok && mbedtls_x509write_crt_set_key_usage(&cert, key_usage) == 0;
  ok = ok && mbedtls_x509write_crt_set_subject_key_identifier(&cert) == 0;
  ok = ok && mbedtls_x509write_crt_set_authority_key_identifier(&cert) == 0;
  if (ok && with_san) {
    const std::vector<unsigned char> san = build_san_extension_value();
    ok = mbedtls_x509write_crt_set_extension(
             &cert, reinterpret_cast<const char*>(kSanOid), sizeof(kSanOid),
             0, san.data(), san.size()) == 0;
  }
  if (ok) {
    unsigned char buffer[8192];
    const int written = mbedtls_x509write_crt_pem(&cert, buffer, sizeof(buffer),
                                                  mbedtls_ctr_drbg_random, &drbg_);
    if (written == 0) {
      pem_out->assign(reinterpret_cast<const char*>(buffer));
      ok = true;
    } else {
      ok = false;
    }
  }
  mbedtls_x509write_crt_free(&cert);
  return ok;
}

bool TlsFixture::generate() {
  const unsigned char personalization[] = "zeta-providers-test-pki";
  const int seed_rc = mbedtls_ctr_drbg_seed(&drbg_, mbedtls_entropy_func, &entropy_,
                            personalization,
                            sizeof(personalization) - 1);
  if (seed_rc != 0) {
    return false;
  }
  const bool keys_ok = make_key(&ca_pk_) && make_key(&server_pk_) && make_key(&self_pk_);
  if (!keys_ok) {
    return false;
  }
  std::string server_pem;
  std::string self_pem;
  if (!write_cert(kCaName, kCaName, &ca_pk_, &ca_pk_, true, 0x01, false,
                  &ca_pem_)) {
    return false;
  }
  if (!write_cert(kServerName, kCaName, &server_pk_, &ca_pk_, false, 0x02,
                  true, &server_pem)) {
    return false;
  }
  if (!write_cert(kServerName, kServerName, &self_pk_, &self_pk_, false, 0x03,
                  true, &self_pem)) {
    return false;
  }
  const bool ca_parsed = parse_cert(&ca_crt_, ca_pem_);
  const bool srv_parsed = parse_cert(&server_crt_, server_pem);
  const bool self_parsed = parse_cert(&self_crt_, self_pem);
  if (!ca_parsed || !srv_parsed || !self_parsed) {
    return false;
  }
  ready_ = true;
  return true;
}

}  // namespace zp_test
