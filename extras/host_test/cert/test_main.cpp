/*
 * Ported from esp-idf-dashio: cert/host_test/test_main.cpp @ d000d56
 * Changes: none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * Host tests for the certificate store (dashio_cert.cpp), with mbedTLS from ESP-IDF and the state
 * in RAM. A test CA signs the device's requests, as the Dash server would. Run with run.sh, which
 * also checks the request with OpenSSL. argv[1]: where to write a request for that check.
 */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS // The request's signature, to check it

#include "dashio_cert.hpp"
#include "dashio_server_ca.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"

CertStore *dashCertDefaultStore() {
    return nullptr; // The tests always pass their own
}

namespace {

int failures = 0;
int checks = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

class RamStore : public CertStore {
public:
    std::vector<uint8_t> blob;
    bool has = false;
    bool failSave = false;
    int saves = 0;

    bool load(std::vector<uint8_t> &out) override {
        if (!has) {
            return false;
        }
        out = blob;
        return true;
    }
    bool save(const std::vector<uint8_t> &in) override {
        if (failSave) {
            return false;
        }
        blob = in;
        has = true;
        saves++;
        return true;
    }
};

const std::string DEVICE_ID = "AA:BB:CC:DD:EE:FF";
const std::string CN = "d-" + DEVICE_ID;

mbedtls_entropy_context entropy;
mbedtls_ctr_drbg_context drbg;
mbedtls_pk_context caKey;
std::vector<uint8_t> caCertDer; // The test CA's own certificate, to install as a CA

void genKeyPk(mbedtls_pk_context *pk) {
    mbedtls_pk_init(pk);
    mbedtls_pk_setup(pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(*pk), mbedtls_ctr_drbg_random, &drbg);
}

std::vector<uint8_t> publicDer(const mbedtls_pk_context *pk) {
    uint8_t buf[200];
    int len = mbedtls_pk_write_pubkey_der(pk, buf, sizeof(buf));
    if (len <= 0) {
        return {};
    }
    return std::vector<uint8_t>(buf + sizeof(buf) - len, buf + sizeof(buf));
}

// A certificate signed by the test CA, for subjectKey
std::vector<uint8_t> sign(mbedtls_pk_context *subjectKey, const std::string &cn, const std::vector<uint8_t> &serial,
                          const char *notAfter = "20311121000000") {
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, subjectKey);
    mbedtls_x509write_crt_set_issuer_key(&crt, &caKey);
    mbedtls_x509write_crt_set_subject_name(&crt, ("CN=" + cn).c_str());
    mbedtls_x509write_crt_set_issuer_name(&crt, "O=Test,CN=Test Device CA");
    mbedtls_x509write_crt_set_serial_raw(&crt, const_cast<unsigned char *>(serial.data()), serial.size());
    mbedtls_x509write_crt_set_validity(&crt, "20261121000000", notAfter);
    uint8_t buf[1024];
    int len = mbedtls_x509write_crt_der(&crt, buf, sizeof(buf), mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_crt_free(&crt);
    if (len <= 0) {
        fprintf(stderr, "Test CA can't sign: -0x%04x\n", -len);
        return {};
    }
    return std::vector<uint8_t>(buf + sizeof(buf) - len, buf + sizeof(buf));
}

// A request from the device, parsed; its key signed into a certificate
struct Request {
    mbedtls_x509_csr csr;
    bool ok = false;
    Request() { mbedtls_x509_csr_init(&csr); }
    ~Request() { mbedtls_x509_csr_free(&csr); }
    Request(const Request &) = delete;
    Request &operator=(const Request &) = delete;

    bool make(bool newKey, DashCert::Error expect = DashCert::OK) {
        std::vector<uint8_t> der;
        DashCert::Error err = DashCert::makeRequest(newKey, der);
        CHECK(err == expect);
        if (err != DashCert::OK) {
            CHECK(der.empty());
            return false;
        }
        ok = mbedtls_x509_csr_parse_der(&csr, der.data(), der.size()) == 0;
        CHECK(ok);
        return ok;
    }
    std::vector<uint8_t> certificate(const std::vector<uint8_t> &serial, const std::string &cn = CN) {
        return sign(&csr.pk, cn, serial);
    }
    std::vector<uint8_t> publicKey() { return publicDer(&csr.pk); }
};

// The CertificationRequestInfo mbedTLS's own writer makes for a request's public key and subject: what dashio_cert.cpp's
// hand-built request must match byte for byte. The private half is a stand-in (the info doesn't hold it; the
// signature, which isn't compared, is then wrong)
std::vector<uint8_t> mbedtlsRequestInfo(const mbedtls_x509_csr &request, const char *subject) {
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    std::vector<uint8_t> info;
    if (mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) == 0) {
        mbedtls_ecp_keypair *key = mbedtls_pk_ec(pk);
        const mbedtls_ecp_keypair *pub = mbedtls_pk_ec(request.pk);
        if ((mbedtls_ecp_group_load(&key->grp, MBEDTLS_ECP_DP_SECP256R1) == 0) && (mbedtls_ecp_copy(&key->Q, &pub->Q) == 0) &&
            (mbedtls_mpi_lset(&key->d, 1) == 0)) {
            mbedtls_x509write_csr writer;
            mbedtls_x509write_csr_init(&writer);
            mbedtls_x509write_csr_set_key(&writer, &pk);
            mbedtls_x509write_csr_set_md_alg(&writer, MBEDTLS_MD_SHA256);
            uint8_t buf[1024];
            int len = -1;
            if (mbedtls_x509write_csr_set_subject_name(&writer, subject) == 0) {
                len = mbedtls_x509write_csr_der(&writer, buf, sizeof(buf), mbedtls_ctr_drbg_random, &drbg);
            }
            mbedtls_x509write_csr_free(&writer);
            mbedtls_x509_csr parsed;
            mbedtls_x509_csr_init(&parsed);
            if ((len > 0) && (mbedtls_x509_csr_parse_der(&parsed, buf + sizeof(buf) - len, len) == 0)) {
                info.assign(parsed.cri.p, parsed.cri.p + parsed.cri.len);
            }
            mbedtls_x509_csr_free(&parsed);
        }
    }
    mbedtls_pk_free(&pk);
    return info;
}

bool infoMatchesMbedtls(const mbedtls_x509_csr &request, const char *subject) {
    std::vector<uint8_t> expected = mbedtlsRequestInfo(request, subject);
    return !expected.empty() && (expected == std::vector<uint8_t>(request.cri.p, request.cri.p + request.cri.len));
}

std::string commonNameOf(const mbedtls_x509_name *names) {
    for (const mbedtls_x509_name *name = names; name != nullptr; name = name->next) {
        if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) == 0) {
            return std::string(reinterpret_cast<const char *>(name->val.p), name->val.len);
        }
    }
    return "";
}

std::vector<uint8_t> loginKeyPublic() {
    CertLogin login;
    if (!DashCert::getLogin(login)) {
        return {};
    }
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    std::vector<uint8_t> out;
    if (mbedtls_pk_parse_key(&pk, login.key.data(), login.key.size(), nullptr, 0, mbedtls_ctr_drbg_random, &drbg) == 0) {
        out = publicDer(&pk);
    }
    mbedtls_pk_free(&pk);
    return out;
}

std::vector<uint8_t> loginCrt() {
    CertLogin login;
    return DashCert::getLogin(login) ? login.crt : std::vector<uint8_t>();
}

void testEpoch() {
    CHECK(DashCert::toEpoch(1970, 1, 1, 0, 0, 0) == 0);
    CHECK(DashCert::toEpoch(1969, 12, 31, 23, 59, 59) == -1);
    CHECK(DashCert::toEpoch(2000, 3, 1, 0, 0, 0) == 951868800);
    CHECK(DashCert::toEpoch(2031, 11, 21, 0, 0, 0) == 1952985600);
    CHECK(DashCert::toEpoch(2051, 11, 4, 20, 41, 14) == 2582743274LL);
    CHECK(DashCert::toEpoch(2100, 2, 28, 12, 0, 0) == 4107499200LL);
}

void testBase64() {
    std::vector<uint8_t> data = {0x00, 0xFF, 0x10, 0x20};
    std::string text = DashCert::base64Encode(data);
    CHECK(text == "AP8QIA==");
    std::vector<uint8_t> back;
    CHECK(DashCert::base64Decode(text, back) && (back == data));
    CHECK(!DashCert::base64Decode("not*base64", back));
    CHECK(DashCert::base64Decode("", back) && back.empty());
}

void testLifecycle(const char *csrPath) {
    RamStore store;
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PASSWORD);
    CertInfo info = DashCert::getInfo();
    CHECK(!info.hasKey && !info.hasCert && info.serial.empty() && (info.lastError == 0));
    CertLogin login;
    CHECK(!DashCert::getLogin(login));

    // The first request: a key is made and kept
    Request first;
    CHECK(first.make(false));
    CHECK(store.saves == 1);
    CHECK(DashCert::getInfo().hasKey);
    CHECK(commonNameOf(&first.csr.subject) == CN);
    CHECK(infoMatchesMbedtls(first.csr, ("CN=" + CN).c_str()));
    uint8_t hash[32];
    mbedtls_sha256(first.csr.cri.p, first.csr.cri.len, hash, 0);
    CHECK(mbedtls_pk_verify(&first.csr.pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), first.csr.sig.p, first.csr.sig.len) == 0);
    CHECK(mbedtls_pk_get_type(&first.csr.pk) == MBEDTLS_PK_ECKEY);
    CHECK(mbedtls_pk_ec(first.csr.pk)->grp.id == MBEDTLS_ECP_DP_SECP256R1);
    if (csrPath != nullptr) {
        FILE *f = fopen(csrPath, "wb");
        if (f != nullptr) {
            fwrite(first.csr.raw.p, 1, first.csr.raw.len, f);
            fclose(f);
        }
    }

    // Asked again without a new key: the same key, nothing saved
    Request again;
    CHECK(again.make(false));
    CHECK(again.publicKey() == first.publicKey());
    CHECK(store.saves == 1);

    // Certificates that mustn't be installed
    uint32_t gen = DashCert::generation();
    CHECK(DashCert::install(first.certificate({0x01}, "d-11:22:33:44:55:66")) == DashCert::CRT_INVALID);
    mbedtls_pk_context stranger;
    genKeyPk(&stranger);
    CHECK(DashCert::install(sign(&stranger, CN, {0x02})) == DashCert::CRT_INVALID);
    mbedtls_pk_free(&stranger);
    CHECK(DashCert::install({0x30, 0x03, 0x01, 0x02, 0x03}) == DashCert::CRT_INVALID);
    CHECK(DashCert::install({}) == DashCert::CRT_INVALID);
    CHECK(DashCert::install(std::vector<uint8_t>(3000, 0x30)) == DashCert::CRT_INVALID);
    CHECK(DashCert::install(first.certificate({0x03}), {0x01, 0x02}) == DashCert::CRT_INVALID); // A CA that doesn't parse
    CHECK(DashCert::state() == CertState::PASSWORD);
    CHECK(DashCert::generation() == gen);
    CHECK(DashCert::setState(CertState::PENDING) == DashCert::CRT_INVALID);
    CHECK(!DashCert::renewalDue(4000000000LL, 1830LL * 24 * 3600)); // No certificate: nothing to renew

    // The certificate for it: PENDING, with the built-in CA
    std::vector<uint8_t> crt1 = first.certificate({0x00, 0x5f, 0x1c});
    CHECK(!DashCert::isInstalled(crt1));
    CHECK(DashCert::install(crt1) == DashCert::OK);
    CHECK(DashCert::isInstalled(crt1));
    CHECK(DashCert::state() == CertState::PENDING);
    info = DashCert::getInfo();
    CHECK(info.hasCert && (info.serial == "5f1c") && (info.notAfter == 1952985600));
    CHECK(DashCert::generation() != gen);
    CHECK(DashCert::getLogin(login));
    CHECK(login.crt == crt1);
    CHECK(login.ca == std::vector<uint8_t>(DASHIO_SERVER_CA_DER, DASHIO_SERVER_CA_DER + DASHIO_SERVER_CA_DER_LEN));
    CHECK(login.clientID == CN);
    CHECK(loginKeyPublic() == first.publicKey());
    CHECK(!DashCert::renewalUntried());

    // PEM, as the modems are given it, parses back
    std::string crtPem = DashCert::toPEM("CERTIFICATE", login.crt);
    CHECK(crtPem.rfind("-----BEGIN CERTIFICATE-----\n", 0) == 0);
    CHECK(crtPem.find("-----END CERTIFICATE-----\n") == crtPem.length() - strlen("-----END CERTIFICATE-----\n"));
    mbedtls_x509_crt pemCrt;
    mbedtls_x509_crt_init(&pemCrt);
    CHECK(mbedtls_x509_crt_parse(&pemCrt, reinterpret_cast<const unsigned char *>(crtPem.c_str()), crtPem.length() + 1) == 0);
    CHECK((pemCrt.raw.len == crt1.size()) && (memcmp(pemCrt.raw.p, crt1.data(), crt1.size()) == 0));
    mbedtls_x509_crt_free(&pemCrt);
    std::string keyPem = DashCert::toPEM("EC PRIVATE KEY", login.key);
    CHECK(keyPem.rfind("-----BEGIN EC PRIVATE KEY-----\n", 0) == 0);
    mbedtls_pk_context pemKey;
    mbedtls_pk_init(&pemKey);
    CHECK(mbedtls_pk_parse_key(&pemKey, reinterpret_cast<const unsigned char *>(keyPem.c_str()), keyPem.length() + 1, nullptr, 0, mbedtls_ctr_drbg_random, &drbg) == 0);
    CHECK(publicDer(&pemKey) == first.publicKey());
    mbedtls_pk_free(&pemKey);
    for (size_t at = keyPem.find('\n') + 1; at < keyPem.rfind("-----END"); at = keyPem.find('\n', at) + 1) {
        CHECK(keyPem.find('\n', at) - at <= 64);
    }
    DashCert::eraseKey(login.key);
    CHECK(login.key.empty());

    CHECK(!DashCert::renewalDue(1952985600, 365 * 24 * 3600)); // PENDING: renewed only in CERT

    // It survives a restart
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PENDING);
    CHECK(DashCert::getInfo().serial == "5f1c");
    CHECK(loginCrt() == crt1);

    // The first login: CERT, kept
    CHECK(DashCert::setState(CertState::CERT) == DashCert::OK);
    DashCert::setLastError(DashCert::CRT_HANDSHAKE_REFUSED);
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::CERT);
    CHECK(DashCert::getInfo().lastError == DashCert::CRT_HANDSHAKE_REFUSED);

    // Due for renewal in the certificate's last year (it ends 1952985600, 2031-11-21)
    const int64_t year = 365 * 24 * 3600;
    CHECK(!DashCert::renewalDue(1952985600 - year - 1, year));
    CHECK(DashCert::renewalDue(1952985600 - year, year));
    CHECK(DashCert::renewalDue(1952985600 + 10, year)); // Expired: still asks
    CHECK(DashCert::renewalDue(1952985600 - year - 1, 1830LL * 24 * 3600)); // A bigger window: due at once

    // A renewal for a new key, refused: back to the first certificate and its key
    Request renew;
    CHECK(renew.make(true));
    CHECK(renew.publicKey() != first.publicKey());
    CHECK(loginKeyPublic() == first.publicKey()); // The new key isn't in use until its certificate is
    CHECK(DashCert::install(renew.certificate({0x0a})) == DashCert::OK);
    CHECK(DashCert::state() == CertState::CERT);
    CHECK(DashCert::renewalUntried());
    CHECK(!DashCert::renewalDue(1952985600, year)); // Not again while one waits to be tried
    CHECK(DashCert::getInfo().serial == "a");
    CHECK(DashCert::getInfo().lastError == 0);
    CHECK(loginKeyPublic() == renew.publicKey());
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK); // An untried renewal survives a restart
    CHECK(DashCert::renewalUntried());
    CHECK(DashCert::rollback() == DashCert::OK);
    CHECK(!DashCert::renewalUntried());
    CHECK(DashCert::getInfo().serial == "5f1c");
    CHECK(loginCrt() == crt1);
    CHECK(loginKeyPublic() == first.publicKey());
    CHECK(DashCert::rollback() == DashCert::CRT_INVALID);

    // Two renewals before either is tried: a rollback goes to the one that has worked
    Request renew2;
    CHECK(renew2.make(true));
    CHECK(DashCert::install(renew2.certificate({0x0b})) == DashCert::OK);
    Request renew3;
    CHECK(renew3.make(true));
    CHECK(DashCert::install(renew3.certificate({0x0c})) == DashCert::OK);
    CHECK(DashCert::getInfo().serial == "c");
    CHECK(DashCert::rollback() == DashCert::OK);
    CHECK(DashCert::getInfo().serial == "5f1c");
    CHECK(loginKeyPublic() == first.publicKey());

    // A renewal that works: the old certificate goes
    Request renew4;
    CHECK(renew4.make(true));
    std::vector<uint8_t> crt4 = renew4.certificate({0x0d});
    CHECK(DashCert::install(crt4) == DashCert::OK);
    CHECK(DashCert::confirm());
    CHECK(!DashCert::renewalUntried());
    CHECK(!DashCert::confirm());
    CHECK(DashCert::rollback() == DashCert::CRT_INVALID);
    CHECK(loginCrt() == crt4);

    // The same certificate again changes nothing
    gen = DashCert::generation();
    CHECK(DashCert::install(crt4) == DashCert::OK);
    CHECK(!DashCert::renewalUntried());
    CHECK(DashCert::generation() == gen);

    // A renewal for the same key
    Request sameKey;
    CHECK(sameKey.make(false));
    CHECK(sameKey.publicKey() == renew4.publicKey());
    CHECK(DashCert::install(sameKey.certificate({0x0e})) == DashCert::OK);
    CHECK(DashCert::renewalUntried());
    CHECK(DashCert::rollback() == DashCert::OK);
    CHECK(loginCrt() == crt4);

    // The CA: the built-in one isn't stored, another one is
    size_t blobSize = store.blob.size();
    CHECK(DashCert::install(crt4, std::vector<uint8_t>(DASHIO_SERVER_CA_DER, DASHIO_SERVER_CA_DER + DASHIO_SERVER_CA_DER_LEN)) == DashCert::OK);
    CHECK(store.blob.size() == blobSize);
    gen = DashCert::generation();
    CHECK(DashCert::install(crt4, caCertDer) == DashCert::OK);
    CHECK(DashCert::getLogin(login) && (login.ca == caCertDer));
    CHECK(DashCert::generation() != gen);
    CHECK(DashCert::install(crt4, std::vector<uint8_t>(DASHIO_SERVER_CA_DER, DASHIO_SERVER_CA_DER + DASHIO_SERVER_CA_DER_LEN)) == DashCert::OK);
    CHECK(DashCert::getLogin(login) && (login.ca.size() == DASHIO_SERVER_CA_DER_LEN));

    // Nothing changes when the store can't save
    store.failSave = true;
    gen = DashCert::generation();
    Request unsaved;
    CHECK(!unsaved.make(true, DashCert::CRT_STORE_ERR));
    Request unsaved2;
    CHECK(unsaved2.make(false)); // An existing key: nothing to save
    CHECK(DashCert::install(unsaved2.certificate({0x0f})) == DashCert::CRT_STORE_ERR);
    CHECK(loginCrt() == crt4);
    CHECK(!DashCert::renewalUntried());
    CHECK(DashCert::setState(CertState::PENDING) == DashCert::CRT_STORE_ERR);
    CHECK(DashCert::state() == CertState::CERT);
    CHECK(DashCert::reset() == DashCert::CRT_STORE_ERR);
    CHECK(DashCert::state() == CertState::CERT);
    CHECK(DashCert::generation() == gen);
    store.failSave = false;

    // A new Dash login: back to PASSWORD, nothing kept
    CHECK(DashCert::reset() == DashCert::OK);
    info = DashCert::getInfo();
    CHECK((info.state == CertState::PASSWORD) && !info.hasKey && !info.hasCert);
    CHECK(!DashCert::getLogin(login));
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PASSWORD);
    CHECK(!DashCert::getInfo().hasKey);
    Request afterReset;
    CHECK(afterReset.make(false));
    CHECK(afterReset.publicKey() != renew4.publicKey());
}

void testBadStore() {
    // A blob that doesn't parse
    RamStore store;
    store.has = true;
    store.blob = {9, 9, 9};
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PASSWORD);
    store.blob = {1, 2, 0, 0, 0xFF, 0xFF}; // A field longer than the blob
    CHECK(DashCert::init(DEVICE_ID, &store) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PASSWORD);

    // A certificate for another device ID can't be used
    RamStore other;
    CHECK(DashCert::init(DEVICE_ID, &other) == DashCert::OK);
    Request request;
    CHECK(request.make(false));
    CHECK(DashCert::install(request.certificate({0x10})) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PENDING);
    CHECK(DashCert::init("11:22:33:44:55:66", &other) == DashCert::OK);
    CHECK(DashCert::state() == CertState::PASSWORD);
    CHECK(!DashCert::getInfo().hasCert);
}

void testEscapedDeviceID() {
    RamStore store;
    const std::string oddID = "dev,1+2=3";
    CHECK(DashCert::init(oddID, &store) == DashCert::OK);
    Request request;
    CHECK(request.make(false));
    CHECK(commonNameOf(&request.csr.subject) == "d-" + oddID);
    CHECK(infoMatchesMbedtls(request.csr, "CN=d-dev\\,1\\+2\\=3"));
}

} // namespace

int main(int argc, char **argv) {
    const char pers[] = "cert_host_test";
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)pers, sizeof(pers) - 1) != 0) {
        fprintf(stderr, "Can't seed the test RNG\n");
        return 1;
    }
    genKeyPk(&caKey);
    caCertDer = sign(&caKey, "Test Device CA", {0x01}, "20511104000000"); // Self-signed, only to install as a CA

    testEpoch();
    testBase64();
    testLifecycle(argc > 1 ? argv[1] : nullptr);
    testBadStore();
    testEscapedDeviceID();

    printf("%d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
