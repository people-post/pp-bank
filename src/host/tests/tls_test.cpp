// CALLS' HTTP binding over TLS: pp::http's TLS server with the binding's bounds on each request.

#include "TestBank.h"

#include "bank/host/HttpBinding.h"
#include "bank/host/Teller.h"

#include <client.h>
#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/ec_key.h>
#include <openssl/evp.h>
#include <openssl/nid.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <ssl.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>

using namespace pp;
using namespace pp::bank::engine;
using namespace pp::bank::engine::test_bank;
using namespace pp::bank::host;

namespace {

struct Pem {
  std::string cert;
  std::string key;
};

std::string bioText(BIO* bio) {
  const uint8_t* data = nullptr;
  size_t length = 0;
  BIO_mem_contents(bio, &data, &length);
  return {reinterpret_cast<const char*>(data), length};
}

bool addExtension(X509* cert, int nid, const char* value) {
  X509V3_CTX ctx;
  X509V3_set_ctx(&ctx, cert, cert, nullptr, nullptr, 0);
  X509_EXTENSION* ext = X509V3_EXT_nconf_nid(nullptr, &ctx, nid, value);
  if (ext == nullptr) {
    return false;
  }
  const bool added = X509_add_ext(cert, ext, -1) == 1;
  X509_EXTENSION_free(ext);
  return added;
}

/** A self-signed P-256 certificate for 127.0.0.1, valid from an hour ago for a day, as PEM. */
std::optional<Pem> selfSigned() {
  EC_KEY* ec = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
  EVP_PKEY* key = EVP_PKEY_new();
  X509* cert = X509_new();
  std::optional<Pem> out;
  if (ec != nullptr && key != nullptr && cert != nullptr && EC_KEY_generate_key(ec) == 1 &&
      EVP_PKEY_assign_EC_KEY(key, ec) == 1) {
    ec = nullptr; // the key owns it
    X509_NAME* name = X509_get_subject_name(cert);
    const bool built =
        X509_set_version(cert, X509_VERSION_3) == 1 && ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1 &&
        X509_gmtime_adj(X509_getm_notBefore(cert), -3600) != nullptr &&
        X509_gmtime_adj(X509_getm_notAfter(cert), 24 * 3600) != nullptr && X509_set_pubkey(cert, key) == 1 &&
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const uint8_t*>("pp-bank test"), -1, -1,
                                   0) == 1 &&
        X509_set_issuer_name(cert, name) == 1 && addExtension(cert, NID_basic_constraints, "critical,CA:TRUE") &&
        addExtension(cert, NID_key_usage, "critical,digitalSignature,keyCertSign") &&
        addExtension(cert, NID_subject_alt_name, "IP:127.0.0.1") && X509_sign(cert, key, EVP_sha256()) > 0;
    BIO* certBio = BIO_new(BIO_s_mem());
    BIO* keyBio = BIO_new(BIO_s_mem());
    if (built && certBio != nullptr && keyBio != nullptr && PEM_write_bio_X509(certBio, cert) == 1 &&
        PEM_write_bio_PrivateKey(keyBio, key, nullptr, nullptr, 0, nullptr, nullptr) == 1) {
      out = Pem{bioText(certBio), bioText(keyBio)};
    }
    BIO_free(certBio);
    BIO_free(keyBio);
  }
  EC_KEY_free(ec);
  EVP_PKEY_free(key);
  X509_free(cert);
  return out;
}

class TlsTest : public ::testing::Test {
protected:
  /** The test's own folder: ctest runs the tests in parallel processes. */
  std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      (std::string("pp_bank_tls_") + ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::unique_ptr<Teller> teller;
  Pem pem;

  void SetUp() override {
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto made = selfSigned();
    ASSERT_TRUE(made);
    pem = *made;
    std::ofstream(dir / "cert.pem", std::ios::binary) << pem.cert;
    std::ofstream(dir / "key.pem", std::ios::binary) << pem.key;
    auto journal = Journal::open((dir / "journal.sqlite").string());
    ASSERT_TRUE(journal);
    BankConfig config;
    config.audience = "12D3KooWBank";
    const auto receipt = person('\x55');
    config.receiptPublicKey = receipt.publicKey;
    config.receiptSecretKey = receipt.secretKey;
    auto bank = Bank::open(config, makeBook(), std::move(journal.value()));
    ASSERT_TRUE(bank) << bank.error().message;
    teller = std::make_unique<Teller>(std::move(bank.value()), [] { return int64_t{20'000}; });
  }

  void TearDown() override {
    teller.reset();
    std::filesystem::remove_all(dir);
  }

  HttpOptions tlsOptions() const {
    HttpOptions options;
    options.base = "/bank";
    options.requestMaxBytes = 4096;
    options.tlsCertFile = (dir / "cert.pem").string();
    options.tlsKeyFile = (dir / "key.pem").string();
    return options;
  }

  /** A client that trusts the test's certificate alone and checks the server's name. */
  std::unique_ptr<httplib::SSLClient> client(int port) const {
    auto c = std::make_unique<httplib::SSLClient>("127.0.0.1", port);
    c->load_ca_cert_store(pem.cert.data(), pem.cert.size());
    c->enable_server_certificate_verification(true);
    c->enable_server_hostname_verification(true);
    c->set_connection_timeout(5, 0);
    c->set_read_timeout(5, 0);
    return c;
  }
};

} // namespace

TEST_F(TlsTest, TheCallsGoOverHttps) {
  HttpBinding binding(*teller, tlsOptions());
  const auto port = binding.start();
  ASSERT_TRUE(port) << port.error().message;
  auto c = client(port.value());
  auto described = c->Post("/bank/describe", "{}", "application/json");
  ASSERT_TRUE(described) << httplib::to_string(described.error());
  EXPECT_EQ(described->status, 200);
  EXPECT_NE(described->body.find("12D3KooWBank"), std::string::npos);

  auto tooBig = c->Post("/bank/describe", std::string(8192, ' '), "application/json");
  ASSERT_TRUE(tooBig);
  EXPECT_EQ(tooBig->status, 413) << "the binding's byte bound holds over TLS";
}

TEST_F(TlsTest, ACertificateWithoutItsKeyIsRefused) {
  auto options = tlsOptions();
  options.tlsKeyFile.clear();
  HttpBinding alone(*teller, options);
  EXPECT_FALSE(alone.start());

  options = tlsOptions();
  options.tlsCertFile = (dir / "missing.pem").string();
  HttpBinding missing(*teller, options);
  EXPECT_FALSE(missing.start());
}
