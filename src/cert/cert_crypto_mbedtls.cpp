/*
 * Ported from esp-idf-dashio: cert/cert_crypto_mbedtls.cpp @ d000d56
 * Changes: wrapped in #ifndef ARDUINO_ARCH_ESP8266 (the ESP8266 build compiles every file in src/); includes "cert/dashio_cert.hpp" and "cert/dashio_cert_crypto.hpp", which are in the shared Dashio library with the rest of cert/; otherwise none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
#ifndef ARDUINO_ARCH_ESP8266

/*
 * cert_crypto_mbedtls.cpp
 *
 * The certificate store's crypto and lock (dashio_cert_crypto.hpp) with mbedTLS: the only file in cert/ that uses
 * mbedTLS or std::mutex, which cert/host_test/run.sh checks. A key is the private key itself, SEC1 DER.
 *
 * Where the C++ library has no std::mutex (a libstdc++ built without threads, as on an Arduino core on Mbed OS, or
 * DASH_CERT_LOCKS_EXTERNAL defined) this file leaves the lock out, and the platform supplies dashCertLock() and
 * dashCertUnlock().
 */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS // A key pair's group and point, as the same code works on mbedTLS 2 and 3

#include "cert/dashio_cert.hpp" // in the shared Dashio library
#include "cert/dashio_cert_crypto.hpp"

#include <cstring>
#include <initializer_list> // libstdc++'s config, for _GLIBCXX_HAS_GTHREADS below

// libstdc++ has std::mutex only when built with threads (_GLIBCXX_HAS_GTHREADS)
#if !defined(DASH_CERT_LOCKS_EXTERNAL) && defined(__GLIBCXX__) && !defined(_GLIBCXX_HAS_GTHREADS)
#define DASH_CERT_LOCKS_EXTERNAL
#endif
#ifndef DASH_CERT_LOCKS_EXTERNAL
#include <mutex>
#endif

#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"

namespace {

    const char *TAG_CERT_CRYPTO = "DashCert";
    const size_t KEY_DER_BUF_LEN = 200; // A P-256 key, SEC1 DER, is about 121 bytes
    const size_t SIGNATURE_BUF_LEN = MBEDTLS_ECDSA_MAX_LEN;

    bool rngReady = false;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;

    // A private key, freed when it goes out of scope
    struct ParsedKey {
        mbedtls_pk_context pk;
        ParsedKey() { mbedtls_pk_init(&pk); }
        ~ParsedKey() { mbedtls_pk_free(&pk); }
        bool parse(const std::vector<uint8_t> &der) {
#if MBEDTLS_VERSION_MAJOR >= 3
            return !der.empty() && (mbedtls_pk_parse_key(&pk, der.data(), der.size(), nullptr, 0, mbedtls_ctr_drbg_random, &drbg) == 0);
#else
            return !der.empty() && (mbedtls_pk_parse_key(&pk, der.data(), der.size(), nullptr, 0) == 0);
#endif
        }
    };

    // A P-256 key pair's public key, uncompressed. False for any other kind of key
    bool p256Public(const mbedtls_pk_context &pk, uint8_t out[DASH_CERT_P256_PUBLIC_LEN]) {
        if (mbedtls_pk_get_type(&pk) != MBEDTLS_PK_ECKEY) {
            return false;
        }
        const mbedtls_ecp_keypair *ec = mbedtls_pk_ec(pk);
        if ((ec == nullptr) || (ec->grp.id != MBEDTLS_ECP_DP_SECP256R1)) {
            return false;
        }
        size_t len = 0;
        return (mbedtls_ecp_point_write_binary(&ec->grp, &ec->Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &len, out, DASH_CERT_P256_PUBLIC_LEN) == 0) &&
               (len == DASH_CERT_P256_PUBLIC_LEN);
    }

} // namespace

bool dashCertCryptoInit() {
    if (!rngReady) {
        const char personalisation[] = "dashio_cert";
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)personalisation, sizeof(personalisation) - 1) != 0) {
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&entropy);
            return false;
        }
        rngReady = true;
    }
    return true;
}

void dashCertZero(void *buf, size_t len) {
    mbedtls_platform_zeroize(buf, len);
}

bool dashCertMakeKey(std::vector<uint8_t> &key) {
    ParsedKey made;
    int ret = mbedtls_pk_setup(&made.pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (ret == 0) {
        ret = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(made.pk), mbedtls_ctr_drbg_random, &drbg);
    }
    uint8_t buf[KEY_DER_BUF_LEN];
    int len = (ret == 0) ? mbedtls_pk_write_key_der(&made.pk, buf, sizeof(buf)) : ret; // At the end of the buffer
    if (len <= 0) {
        ESP_LOGE(TAG_CERT_CRYPTO, "Can't make a key pair: -0x%04x", (unsigned int)-len);
        return false;
    }
    if (!key.empty()) {
        dashCertZero(key.data(), key.size());
    }
    key.assign(buf + sizeof(buf) - len, buf + sizeof(buf));
    dashCertZero(buf, sizeof(buf));
    return true;
}

bool dashCertPublicKey(const std::vector<uint8_t> &key, uint8_t publicKey[DASH_CERT_P256_PUBLIC_LEN]) {
    ParsedKey parsed;
    return parsed.parse(key) && p256Public(parsed.pk, publicKey);
}

bool dashCertSign(const std::vector<uint8_t> &key, const uint8_t *data, size_t len, std::vector<uint8_t> &signature) {
    ParsedKey parsed;
    if (!parsed.parse(key)) {
        ESP_LOGE(TAG_CERT_CRYPTO, "Can't load the key to sign with");
        return false;
    }
    uint8_t hash[32];
    uint8_t sig[SIGNATURE_BUF_LEN];
    size_t sigLen = 0;
#if MBEDTLS_VERSION_MAJOR >= 3
    int ret = mbedtls_sha256(data, len, hash, 0);
    if (ret == 0) {
        ret = mbedtls_pk_sign(&parsed.pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), sig, sizeof(sig), &sigLen, mbedtls_ctr_drbg_random, &drbg);
    }
#else
    int ret = mbedtls_sha256_ret(data, len, hash, 0);
    if (ret == 0) {
        ret = mbedtls_pk_sign(&parsed.pk, MBEDTLS_MD_SHA256, hash, sizeof(hash), sig, &sigLen, mbedtls_ctr_drbg_random, &drbg);
    }
#endif
    if (ret != 0) {
        ESP_LOGE(TAG_CERT_CRYPTO, "Can't sign: -0x%04x", (unsigned int)-ret);
        return false;
    }
    signature.assign(sig, sig + sigLen);
    return true;
}

bool dashCertParse(const std::vector<uint8_t> &der, DashCertParsed &parsed) {
    if (der.empty()) {
        return false;
    }
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    bool ok = (mbedtls_x509_crt_parse_der(&crt, der.data(), der.size()) == 0);
    if (ok) {
        uint8_t pub[DASH_CERT_P256_PUBLIC_LEN];
        if (p256Public(crt.pk, pub)) {
            parsed.publicKey.assign(pub, pub + sizeof(pub));
        } else {
            parsed.publicKey.clear();
        }
        parsed.commonName.clear();
        for (const mbedtls_x509_name *name = &crt.subject; name != nullptr; name = name->next) {
            if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) == 0) {
                parsed.commonName.assign(reinterpret_cast<const char *>(name->val.p), name->val.len);
                break;
            }
        }
        parsed.serial.assign(crt.serial.p, crt.serial.p + crt.serial.len);
        const mbedtls_x509_time &t = crt.valid_to;
        parsed.notAfter = DashCert::toEpoch(t.year, t.mon, t.day, t.hour, t.min, t.sec);
    }
    mbedtls_x509_crt_free(&crt);
    return ok;
}

std::string dashCertBase64Encode(const std::vector<uint8_t> &data) {
    size_t len = 0;
    mbedtls_base64_encode(nullptr, 0, &len, data.data(), data.size()); // The length, with a terminator
    std::string out(len, '\0');
    if ((len == 0) || (mbedtls_base64_encode(reinterpret_cast<unsigned char *>(&out[0]), len, &len, data.data(), data.size()) != 0)) {
        return "";
    }
    out.resize(len);
    return out;
}

bool dashCertBase64Decode(const std::string &text, std::vector<uint8_t> &data) {
    size_t len = 0;
    const unsigned char *src = reinterpret_cast<const unsigned char *>(text.data());
    int ret = mbedtls_base64_decode(nullptr, 0, &len, src, text.length());
    if ((ret != 0) && (ret != MBEDTLS_ERR_BASE64_BUFFER_TOO_SMALL)) {
        return false;
    }
    data.resize(len);
    if ((len > 0) && (mbedtls_base64_decode(data.data(), len, &len, src, text.length()) != 0)) {
        data.clear();
        return false;
    }
    data.resize(len);
    return true;
}

#ifndef DASH_CERT_LOCKS_EXTERNAL
namespace {
    // Made on first use rather than at start-up: a global with a constructor stays in every application that links
    // this file, even one that never calls it
    std::mutex &certMutex() {
        static std::mutex value;
        return value;
    }
} // namespace

void dashCertLock() {
    certMutex().lock();
}

void dashCertUnlock() {
    certMutex().unlock();
}
#endif

#endif // ARDUINO_ARCH_ESP8266
