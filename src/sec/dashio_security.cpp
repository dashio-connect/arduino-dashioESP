/*
 * Ported from esp-idf-dashio: sec/dashio_security.cpp @ 7e90e6d
 * Changes: wrapped in #ifndef ARDUINO_ARCH_ESP8266 (the ESP8266 build compiles every file in src/); otherwise none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
#ifndef ARDUINO_ARCH_ESP8266

/*
 * dashio_security.cpp
 *
 * DashIO session security, the device (responder) side: zephyr-dashio's src/security/dashio_security.c on mbedTLS.
 * Wire compatible with the Dash app on BLE and TCP. See dashio_security.hpp, and docs/security.md.
 */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS // The curve's generator, for the fixed key of the test vectors

#include "dashio_security.hpp"

#include <cerrno>
#include <cstring>
#include <mutex>
#include <vector>

#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

// Turned on by the library's Kconfig (DASHIO_SECURITY_MBEDTLS); missing only if a project's sdkconfig overrides it
#if !defined(MBEDTLS_HKDF_C) || !defined(MBEDTLS_GCM_C) || !defined(MBEDTLS_ECDH_C) || \
    !defined(MBEDTLS_ECP_DP_CURVE25519_ENABLED)
#error "DashIO security needs mbedTLS's HKDF, GCM, ECDH and Curve25519 (menuconfig: Component config, mbedTLS)"
#endif

namespace {

const char *TAG_SEC = "DashSec";

constexpr size_t GCM_TAG_LEN = 16;
constexpr size_t GCM_NONCE_LEN = 12;
constexpr size_t CONFIRM_TAG_LEN = 32;
constexpr size_t MAX_PASSWORD_LEN = 64;
constexpr size_t MAX_COUNTER_DIGITS = 20; // UINT64_MAX

const char INFO_INIT_TO_RESP[] = "dash-initiator-to-responder";
const char INFO_RESP_TO_INIT[] = "dash-responder-to-initiator";
const char INFO_CONFIRM[] = "dash-key-confirmation";

// Made on first use rather than at start-up: a global with a constructor stays in every application that
// links this file, even one that never calls it.
std::mutex &sessionMutex() { // Every session's: as zephyr-dashio's one lock
    static std::mutex value;
    return value;
}
std::mutex &rngMutex() {
    static std::mutex value;
    return value;
}

mbedtls_entropy_context entropy;
mbedtls_ctr_drbg_context drbg;
bool drbgSeeded = false;

// Call with rngMutex held
bool seedDrbg() {
    if (!drbgSeeded) {
        static const char personalization[] = "dash-security";
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)personalization,
                                  sizeof(personalization) - 1) != 0) {
            ESP_LOGE(TAG_SEC, "DRBG seed failed");
            mbedtls_ctr_drbg_free(&drbg);
            mbedtls_entropy_free(&entropy);
            return false;
        }
        drbgSeeded = true;
    }
    return true;
}

// For mbedTLS's f_rng
int rngCallback(void *, unsigned char *out, size_t len) {
    return dashSecRandom(out, len) ? 0 : MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
}

void zero(void *buf, size_t len) {
    mbedtls_platform_zeroize(buf, len);
}

// Base64 that must give exactly expectedLen bytes
bool b64DecodeExact(uint8_t *dst, size_t expectedLen, const std::string &src) {
    size_t olen = 0;
    return (mbedtls_base64_decode(dst, expectedLen, &olen, (const unsigned char *)src.data(), src.size()) == 0) &&
           (olen == expectedLen);
}

void b64Append(std::string &out, const uint8_t *src, size_t len) {
    if (len == 0) {
        return;
    }
    size_t olen = 0;
    size_t start = out.size();
    out.resize(start + ((len + 2) / 3) * 4 + 1);
    mbedtls_base64_encode((unsigned char *)&out[start], out.size() - start, &olen, src, len);
    out.resize(start + olen);
}

int hkdfSha256(const uint8_t *salt, size_t saltLen, const uint8_t *ikm, size_t ikmLen, const char *info,
               uint8_t out[DASH_SEC_KEY_LEN]) {
    int ret = mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, saltLen, ikm, ikmLen,
                           (const unsigned char *)info, strlen(info), out, DASH_SEC_KEY_LEN);
    if (ret != 0) {
        ESP_LOGE(TAG_SEC, "HKDF failed: -0x%04x", (unsigned int)-ret);
        return -EIO;
    }
    return 0;
}

// Make (or, for the test vectors, take) an X25519 key pair, and the shared secret with the peer's public key.
// Both keys and the secret are raw 32 bytes, little endian, as RFC 7748 and the Dash app have them.
int x25519Exchange(const uint8_t *fixedPrivate, const uint8_t peerPub[DASH_SEC_PUB_KEY_LEN],
                   uint8_t myPub[DASH_SEC_PUB_KEY_LEN], uint8_t shared[32]) {
    mbedtls_ecp_group grp;
    mbedtls_mpi d, z;
    mbedtls_ecp_point Q, peer;
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&z);
    mbedtls_ecp_point_init(&Q);
    mbedtls_ecp_point_init(&peer);

    int ret = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519);
    if ((ret == 0) && (fixedPrivate != nullptr)) {
        // As RFC 7748 decodes a scalar: the low 3 bits and bit 255 clear, bit 254 set
        ret = mbedtls_mpi_read_binary_le(&d, fixedPrivate, 32);
        for (int bit : {0, 1, 2, 255}) {
            if (ret == 0) {
                ret = mbedtls_mpi_set_bit(&d, bit, 0);
            }
        }
        if (ret == 0) {
            ret = mbedtls_mpi_set_bit(&d, 254, 1);
        }
        if (ret == 0) {
            ret = mbedtls_ecp_mul(&grp, &Q, &d, &grp.G, rngCallback, nullptr);
        }
    } else if (ret == 0) {
        ret = mbedtls_ecp_gen_keypair(&grp, &d, &Q, rngCallback, nullptr);
    }
    size_t olen = 0;
    if (ret == 0) { // A Montgomery point is its X coordinate, little endian
        ret = mbedtls_ecp_point_write_binary(&grp, &Q, MBEDTLS_ECP_PF_UNCOMPRESSED, &olen, myPub,
                                             DASH_SEC_PUB_KEY_LEN);
        if ((ret == 0) && (olen != DASH_SEC_PUB_KEY_LEN)) {
            ret = -1;
        }
    }
    if (ret == 0) {
        ret = mbedtls_ecp_point_read_binary(&grp, &peer, peerPub, DASH_SEC_PUB_KEY_LEN); // Masks the top bit
    }
    if (ret == 0) {
        ret = mbedtls_ecdh_compute_shared(&grp, &z, &peer, &d, rngCallback, nullptr);
    }
    if (ret == 0) {
        ret = mbedtls_mpi_write_binary_le(&z, shared, 32);
    }

    mbedtls_ecp_point_free(&peer);
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&d); // Wipes it
    mbedtls_ecp_group_free(&grp);
    if (ret != 0) {
        ESP_LOGE(TAG_SEC, "X25519 exchange failed: -0x%04x", (unsigned int)-ret);
        return -EIO;
    }
    return 0;
}

// The responder's keys: tx, rx and the confirmation key, from the shared secret and a password
int deriveSessionKeys(const DashSecSession &s, const uint8_t *password, size_t passwordLen,
                      uint8_t txKey[DASH_SEC_KEY_LEN], uint8_t rxKey[DASH_SEC_KEY_LEN],
                      uint8_t confirmKey[DASH_SEC_KEY_LEN]) {
    if (passwordLen > MAX_PASSWORD_LEN) {
        return -EINVAL;
    }
    uint8_t salt[2 * DASH_SEC_NONCE_LEN];
    uint8_t ikm[sizeof(s.shared) + MAX_PASSWORD_LEN];
    memcpy(salt, s.initiatorNonce, DASH_SEC_NONCE_LEN);
    memcpy(salt + DASH_SEC_NONCE_LEN, s.responderNonce, DASH_SEC_NONCE_LEN);
    memcpy(ikm, s.shared, sizeof(s.shared));
    if (passwordLen > 0) {
        memcpy(ikm + sizeof(s.shared), password, passwordLen);
    }
    size_t ikmLen = sizeof(s.shared) + passwordLen;

    // The responder receives with the initiator-to-responder key and sends with the other
    int ret = hkdfSha256(salt, sizeof(salt), ikm, ikmLen, INFO_INIT_TO_RESP, rxKey);
    if (ret == 0) {
        ret = hkdfSha256(salt, sizeof(salt), ikm, ikmLen, INFO_RESP_TO_INIT, txKey);
    }
    if (ret == 0) {
        ret = hkdfSha256(salt, sizeof(salt), ikm, ikmLen, INFO_CONFIRM, confirmKey);
    }
    zero(ikm, sizeof(ikm));
    return ret;
}

void sessionReset(DashSecSession &s) {
    zero(&s, sizeof(s));
    s.authState = DashSecAuth::NOT_AUTH;
}

// Forget the handshake: its keys and secrets, not the keys in use
void handshakeReset(DashSecSession &s) {
    zero(s.initiatorPub, sizeof(s.initiatorPub));
    zero(s.responderPub, sizeof(s.responderPub));
    zero(s.initiatorNonce, sizeof(s.initiatorNonce));
    zero(s.responderNonce, sizeof(s.responderNonce));
    zero(s.nextTxKey, sizeof(s.nextTxKey));
    zero(s.nextRxKey, sizeof(s.nextRxKey));
    zero(s.confirmKey, sizeof(s.confirmKey));
    zero(s.shared, sizeof(s.shared));
    s.handshake = false;
}

// The handshake's keys from now on, each direction's counter from 0
void useNextKeys(DashSecSession &s) {
    memcpy(s.txKey, s.nextTxKey, DASH_SEC_KEY_LEN);
    memcpy(s.rxKey, s.nextRxKey, DASH_SEC_KEY_LEN);
    s.txCounter = 0;
    s.rxCounter = 0;
    s.keysReady = true;
    s.rekeying = false;
}

// Call with sessionMutex held
int responderConnectLocked(DashSecSession &s, const std::string &nonceB64, const std::string &pubB64,
                           const uint8_t *password, size_t passwordLen, bool keep, const uint8_t *fixedPrivate,
                           const uint8_t *fixedNonce, std::string &outNonceB64, std::string &outPubB64) {
    keep = keep && (s.authState == DashSecAuth::AUTHENTICATED);
    if (keep) {
        handshakeReset(s);
    } else {
        sessionReset(s);
    }

    int ret = 0;
    if ((nonceB64.size() != DASH_SEC_NONCE_B64_LEN) || (pubB64.size() != DASH_SEC_PUB_KEY_B64_LEN) ||
        (passwordLen > MAX_PASSWORD_LEN) || !b64DecodeExact(s.initiatorNonce, DASH_SEC_NONCE_LEN, nonceB64) ||
        !b64DecodeExact(s.initiatorPub, DASH_SEC_PUB_KEY_LEN, pubB64)) {
        ret = -EINVAL;
    }
    if (ret == 0) {
        if (fixedNonce != nullptr) {
            memcpy(s.responderNonce, fixedNonce, DASH_SEC_NONCE_LEN);
        } else if (!dashSecRandom(s.responderNonce, DASH_SEC_NONCE_LEN)) {
            ret = -EIO;
        }
    }
    if (ret == 0) { // The shared secret is kept until the tag, so other passwords can be tried (verifyTag)
        ret = x25519Exchange(fixedPrivate, s.initiatorPub, s.responderPub, s.shared);
    }
    if (ret == 0) {
        ret = deriveSessionKeys(s, password, passwordLen, s.nextTxKey, s.nextRxKey, s.confirmKey);
    }
    if (ret == 0) {
        outNonceB64.clear();
        outPubB64.clear();
        b64Append(outNonceB64, s.responderNonce, DASH_SEC_NONCE_LEN);
        b64Append(outPubB64, s.responderPub, DASH_SEC_PUB_KEY_LEN);
        s.handshake = true;
        if (keep) {
            s.rekeying = true; // The keys in use stay until the tag verifies
        } else {
            useNextKeys(s); // BLE: an ENC may come before the tag
        }
    } else {
        sessionReset(s); // Even a kept session: a bad CONNECT ends it
    }
    return ret;
}

// Constant time check of a confirmation tag against a confirmation key
bool tagMatches(const DashSecSession &s, const uint8_t confirmKey[DASH_SEC_KEY_LEN],
                const uint8_t tag[CONFIRM_TAG_LEN]) {
    uint8_t transcript[2 * DASH_SEC_PUB_KEY_LEN + 2 * DASH_SEC_NONCE_LEN];
    uint8_t expected[CONFIRM_TAG_LEN];
    // Both public keys, then both nonces, the initiator's first
    memcpy(transcript, s.initiatorPub, DASH_SEC_PUB_KEY_LEN);
    memcpy(transcript + DASH_SEC_PUB_KEY_LEN, s.responderPub, DASH_SEC_PUB_KEY_LEN);
    memcpy(transcript + 2 * DASH_SEC_PUB_KEY_LEN, s.initiatorNonce, DASH_SEC_NONCE_LEN);
    memcpy(transcript + 2 * DASH_SEC_PUB_KEY_LEN + DASH_SEC_NONCE_LEN, s.responderNonce, DASH_SEC_NONCE_LEN);

    bool ok = false;
    if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), confirmKey, DASH_SEC_KEY_LEN, transcript,
                        sizeof(transcript), expected) == 0) {
        uint8_t diff = 0;
        for (size_t i = 0; i < CONFIRM_TAG_LEN; i++) {
            diff |= expected[i] ^ tag[i];
        }
        ok = (diff == 0);
    }
    zero(expected, sizeof(expected));
    return ok;
}

void buildGcmNonce(uint8_t nonce[GCM_NONCE_LEN], uint64_t counter) {
    memset(nonce, 0, 4);
    for (int i = 0; i < 8; i++) {
        nonce[4 + i] = (uint8_t)(counter >> (8 * (7 - i)));
    }
}

// AES-256-GCM in one call. ENCRYPT: in is the plaintext, tag is written. DECRYPT: in is the ciphertext, tag checked
int gcm(bool encrypt, const uint8_t key[DASH_SEC_KEY_LEN], uint64_t counter, const std::string &aad,
        const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[GCM_TAG_LEN]) {
    uint8_t nonce[GCM_NONCE_LEN];
    buildGcmNonce(nonce, counter);
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int ret = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, DASH_SEC_KEY_LEN * 8);
    if (ret == 0) {
        if (encrypt) {
            ret = mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, len, nonce, sizeof(nonce),
                                            (const unsigned char *)aad.data(), aad.size(), in, out, GCM_TAG_LEN, tag);
        } else {
            ret = mbedtls_gcm_auth_decrypt(&ctx, len, nonce, sizeof(nonce), (const unsigned char *)aad.data(),
                                           aad.size(), tag, GCM_TAG_LEN, in, out);
        }
    }
    mbedtls_gcm_free(&ctx); // Wipes the key schedule
    return ret;
}

std::string buildAad(const char *deviceID, size_t idLen) {
    std::string aad = "\t";
    aad.append(deviceID, idLen);
    aad += "\tENC\t\n";
    return aad;
}

bool parseCounter(const std::string &str, uint64_t &counter) {
    if (str.empty() || (str.size() > MAX_COUNTER_DIGITS)) {
        return false;
    }
    uint64_t value = 0;
    for (char c : str) {
        if ((c < '0') || (c > '9')) {
            return false;
        }
        uint64_t digit = (uint64_t)(c - '0');
        if (value > (UINT64_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    counter = value;
    return true;
}

} // namespace

bool dashSecRandom(uint8_t *out, size_t len) {
    std::lock_guard<std::mutex> lock(rngMutex());
    if (!seedDrbg()) {
        return false;
    }
    while (len > 0) { // At most MBEDTLS_CTR_DRBG_MAX_REQUEST a call
        size_t n = (len > MBEDTLS_CTR_DRBG_MAX_REQUEST) ? MBEDTLS_CTR_DRBG_MAX_REQUEST : len;
        if (mbedtls_ctr_drbg_random(&drbg, out, n) != 0) {
            return false;
        }
        out += n;
        len -= n;
    }
    return true;
}

void DashSecSession::reset() {
    std::lock_guard<std::mutex> lock(sessionMutex());
    sessionReset(*this);
}

int DashSecSession::responderConnect(const std::string &nonceB64, const std::string &pubB64, const uint8_t *password,
                                     size_t passwordLen, bool keep, std::string &outNonceB64,
                                     std::string &outPubB64) {
    std::lock_guard<std::mutex> lock(sessionMutex());
    return responderConnectLocked(*this, nonceB64, pubB64, password, passwordLen, keep, nullptr, nullptr,
                                  outNonceB64, outPubB64);
}

int DashSecSession::responderConnectFixed(const std::string &nonceB64, const std::string &pubB64,
                                          const uint8_t *password, size_t passwordLen, bool keep,
                                          const uint8_t privateKey[32], const uint8_t nonce[DASH_SEC_NONCE_LEN],
                                          std::string &outNonceB64, std::string &outPubB64) {
    std::lock_guard<std::mutex> lock(sessionMutex());
    return responderConnectLocked(*this, nonceB64, pubB64, password, passwordLen, keep, privateKey, nonce,
                                  outNonceB64, outPubB64);
}

bool DashSecSession::verifyTag(const std::string &tagB64, const DashSecPassword *alts, size_t numAlts) {
    std::lock_guard<std::mutex> lock(sessionMutex());
    uint8_t tag[CONFIRM_TAG_LEN];
    bool ok = false;
    bool alt = false;

    // A repeated tag after the handshake is checked again, as BLE always did
    if ((handshake || (authState == DashSecAuth::AUTHENTICATED)) && (tagB64.size() == DASH_SEC_TAG_B64_LEN) &&
        b64DecodeExact(tag, sizeof(tag), tagB64)) {
        ok = tagMatches(*this, confirmKey, tag);

        // Other passwords only during the handshake: the shared secret goes after it
        for (size_t i = 0; !ok && handshake && (alts != nullptr) && (i < numAlts); i++) {
            uint8_t tx[DASH_SEC_KEY_LEN], rx[DASH_SEC_KEY_LEN], confirm[DASH_SEC_KEY_LEN];
            if ((deriveSessionKeys(*this, alts[i].password, alts[i].len, tx, rx, confirm) == 0) &&
                tagMatches(*this, confirm, tag)) {
                memcpy(nextTxKey, tx, DASH_SEC_KEY_LEN);
                memcpy(nextRxKey, rx, DASH_SEC_KEY_LEN);
                memcpy(confirmKey, confirm, DASH_SEC_KEY_LEN);
                ok = true;
                alt = true;
            }
            zero(tx, sizeof(tx));
            zero(rx, sizeof(rx));
            zero(confirm, sizeof(confirm));
        }
    }

    if (ok) {
        // A new session (BLE) already uses the keys, unless another password matched; a kept one (TCP's rekey)
        // switches to them here
        if (alt || rekeying) {
            useNextKeys(*this);
        }
        // The secret and the next keys are no longer needed; the transcript and confirmation key stay, for a
        // repeated tag
        zero(shared, sizeof(shared));
        zero(nextTxKey, sizeof(nextTxKey));
        zero(nextRxKey, sizeof(nextRxKey));
        handshake = false;
        authState = DashSecAuth::AUTHENTICATED;
    } else {
        sessionReset(*this);
        authState = DashSecAuth::AUTH_FAIL;
    }
    zero(tag, sizeof(tag));
    return ok;
}

bool DashSecSession::isAuthenticated() const {
    std::lock_guard<std::mutex> lock(sessionMutex());
    return authState == DashSecAuth::AUTHENTICATED;
}

bool DashSecSession::hasKeys() const {
    std::lock_guard<std::mutex> lock(sessionMutex());
    return keysReady;
}

int DashSecSession::encryptMessage(const char *message, size_t len, size_t maxPlaintext, std::string &out) {
    // Split "\t<id>\t<rest>\n"
    if ((message == nullptr) || (len < 2) || (message[0] != '\t')) {
        return -EINVAL;
    }
    const char *id = message + 1;
    const char *idEnd = static_cast<const char *>(memchr(id, '\t', len - 1));
    if (idEnd == nullptr) {
        return -EINVAL;
    }
    size_t idLen = idEnd - id;
    const char *rest = idEnd + 1;
    size_t restLen = len - (rest - message);
    if ((restLen > 0) && (rest[restLen - 1] == '\n')) {
        restLen--;
    }
    if (restLen > maxPlaintext) {
        return -EMSGSIZE;
    }

    std::string aad = buildAad(id, idLen);
    std::vector<uint8_t> cipher(restLen > 0 ? restLen : 1);
    uint8_t tag[GCM_TAG_LEN];
    uint64_t counter;
    {
        std::lock_guard<std::mutex> lock(sessionMutex());
        if (!keysReady) {
            return -ENOTCONN;
        }
        counter = txCounter;
        if (gcm(true, txKey, counter, aad, (const uint8_t *)rest, restLen, cipher.data(), tag) != 0) {
            ESP_LOGE(TAG_SEC, "GCM encrypt failed");
            return -EIO;
        }
        txCounter++;
    }

    // "\t<id>\tENC\t" + counter + "\t" + tag + "\t" + cipher + "\n"
    out.clear();
    out.reserve(aad.size() + 24 + 26 + ((restLen + 2) / 3) * 4);
    out.append(aad, 0, aad.size() - 1); // Without the AAD's newline
    out += std::to_string(counter);
    out += '\t';
    b64Append(out, tag, GCM_TAG_LEN);
    out += '\t';
    b64Append(out, cipher.data(), restLen);
    out += '\n';
    zero(cipher.data(), cipher.size());
    return 0;
}

int DashSecSession::decryptMessage(const std::string &deviceID, const std::string &counterStr,
                                   const std::string &gcmTagB64, const std::string &cipherB64, size_t maxPlaintext,
                                   std::string &out) {
    uint64_t counter;
    uint8_t tag[GCM_TAG_LEN];
    if (!parseCounter(counterStr, counter) || (gcmTagB64.size() != DASH_SEC_GCM_TAG_B64_LEN) ||
        !b64DecodeExact(tag, GCM_TAG_LEN, gcmTagB64)) {
        return -EINVAL;
    }
    size_t cipherLen = 0;
    std::vector<uint8_t> cipher;
    if (!cipherB64.empty()) {
        if (cipherB64.size() / 4 * 3 > maxPlaintext + 3) { // Before decoding it: an upper bound
            return -EMSGSIZE;
        }
        cipher.resize(cipherB64.size() / 4 * 3 + 3);
        if (mbedtls_base64_decode(cipher.data(), cipher.size(), &cipherLen, (const unsigned char *)cipherB64.data(),
                                  cipherB64.size()) != 0) {
            return -EINVAL;
        }
        if (cipherLen > maxPlaintext) {
            return -EMSGSIZE;
        }
    }

    std::string aad = buildAad(deviceID.data(), deviceID.size());
    std::string plain(cipherLen, '\0');
    int ret;
    {
        std::lock_guard<std::mutex> lock(sessionMutex());
        if (!keysReady) {
            ret = -ENOTCONN;
        } else if (counter < rxCounter) {
            ESP_LOGW(TAG_SEC, "ENC replay refused: counter %llu < %llu", (unsigned long long)counter,
                     (unsigned long long)rxCounter);
            ret = -EALREADY;
        } else {
            ret = (gcm(false, rxKey, counter, aad, cipher.data(), cipherLen, (uint8_t *)&plain[0], tag) == 0) ? 0
                                                                                                             : -EBADMSG;
            if (ret == 0) {
                rxCounter = counter + 1;
            }
        }
    }
    if (ret == 0) {
        out.clear();
        out.reserve(deviceID.size() + cipherLen + 3);
        out += '\t';
        out += deviceID;
        out += '\t';
        out += plain;
        out += '\n';
    }
    if (!cipher.empty()) {
        zero(cipher.data(), cipher.size());
    }
    if (!plain.empty()) {
        zero(&plain[0], plain.size());
    }
    return ret;
}

// ---- TCP's rules ----

std::string dashSecMessageControl(const char *message, size_t len) {
    if ((len < 2) || (message[0] != '\t')) {
        return "";
    }
    const char *id = static_cast<const char *>(memchr(message + 1, '\t', len - 1));
    if (id == nullptr) { // "\tWHO\n" has no device ID
        const char *end = static_cast<const char *>(memchr(message + 1, '\n', len - 1));
        return std::string(message + 1, (end != nullptr) ? (size_t)(end - message - 1) : len - 1);
    }
    const char *start = id + 1;
    const char *end = start;
    while ((end < message + len) && (*end != '\t') && (*end != '\n')) {
        end++;
    }
    return std::string(start, end - start);
}

DashSecTcpAction dashSecTcpIncoming(const std::string &control) {
    if (control == "WHO") {
        return DashSecTcpAction::HANDLE;
    } else if (control == "CONNECT") {
        return DashSecTcpAction::CONNECT;
    } else if (control == "SEC") {
        return DashSecTcpAction::SEC;
    } else if (control == "ENC") {
        return DashSecTcpAction::DECRYPT;
    }
    return DashSecTcpAction::DROP;
}

bool dashSecTcpDecryptedAllowed(const std::string &control) {
    return (control != "CONNECT") && (control != "SEC") && (control != "ENC");
}

std::string dashSecTcpOutgoing(DashSecSession &session, const std::string &messages, size_t maxPlaintext,
                               int *skipped) {
    std::string out;
    std::string encrypted;
    bool authenticated = session.isAuthenticated();
    size_t start = 0;
    while (start < messages.size()) {
        size_t end = messages.find('\n', start);
        size_t len = ((end == std::string::npos) ? messages.size() : end + 1) - start;
        const char *message = messages.data() + start;
        if (authenticated) {
            if (session.encryptMessage(message, len, maxPlaintext, encrypted) == 0) {
                out += encrypted;
            } else if (skipped != nullptr) {
                (*skipped)++;
            }
        } else if (dashSecMessageControl(message, len) == "WHO") { // The security level, before the handshake
            out.append(message, len);
        }
        start += len;
    }
    if (!encrypted.empty()) {
        zero(&encrypted[0], encrypted.size());
    }
    return out;
}

#endif // ARDUINO_ARCH_ESP8266
