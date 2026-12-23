/*
 * Ported from esp-idf-dashio: sec/sec_crypto_mbedtls.cpp @ 28980a1
 * Changes: wrapped in #ifndef ARDUINO_ARCH_ESP8266 (the ESP8266 build compiles every file in src/); includes "sec/dashio_sec_crypto.hpp" and "sec/dashio_sec_lock.hpp", which are in the shared Dashio library with the rest of sec/; otherwise none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
#ifndef ARDUINO_ARCH_ESP8266

/*
 * sec_crypto_mbedtls.cpp
 *
 * dashio_sec_crypto.hpp on mbedTLS, the only file in sec/ that calls it, and dashio_sec_lock.hpp's locks on
 * std::mutex. A platform without mbedTLS replaces this file and keeps the rest of sec/. A platform with mbedTLS but
 * no std::mutex (a libstdc++ built without threads, as on an Arduino core on Mbed OS, or DASH_SEC_LOCKS_EXTERNAL
 * defined) uses this file unchanged and supplies dashSecLock() and dashSecUnlock() itself.
 */

#define MBEDTLS_ALLOW_PRIVATE_ACCESS // The curve's generator, for the fixed key of the test vectors

#include "sec/dashio_sec_crypto.hpp" // in the shared Dashio library
#include "sec/dashio_sec_lock.hpp"   // in the shared Dashio library

#include <initializer_list> // The range for over the clamped bits: Linux GCC needs it named

// libstdc++ has std::mutex only when built with threads (_GLIBCXX_HAS_GTHREADS, from <initializer_list>'s config)
#if !defined(DASH_SEC_LOCKS_EXTERNAL) && defined(__GLIBCXX__) && !defined(_GLIBCXX_HAS_GTHREADS)
#define DASH_SEC_LOCKS_EXTERNAL
#endif
#ifndef DASH_SEC_LOCKS_EXTERNAL
#include <mutex>
#endif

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

mbedtls_entropy_context entropy;
mbedtls_ctr_drbg_context drbg;
bool drbgSeeded = false;

// Call with the rng lock held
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

#ifndef DASH_SEC_LOCKS_EXTERNAL
// sec/'s locks. Made on first use rather than at start-up: a global with a constructor stays in every application
// that links this file, even one that never calls it.
std::mutex &lockFor(DashSecLockId id) {
    static std::mutex session;
    static std::mutex keys;
    static std::mutex rng;
    switch (id) {
    case DashSecLockId::session: return session;
    case DashSecLockId::keys: return keys;
    case DashSecLockId::rng: break;
    }
    return rng;
}
#endif

} // namespace

#ifndef DASH_SEC_LOCKS_EXTERNAL
void dashSecLock(DashSecLockId id) {
    lockFor(id).lock();
}

void dashSecUnlock(DashSecLockId id) {
    lockFor(id).unlock();
}
#endif

bool dashSecRandom(uint8_t *out, size_t len) {
    DashSecLockGuard lock(DashSecLockId::rng);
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

void dashSecZero(void *buf, size_t len) {
    mbedtls_platform_zeroize(buf, len);
}

bool dashSecBase64Encode(char *dst, size_t dstSize, size_t *olen, const uint8_t *src, size_t len) {
    return mbedtls_base64_encode((unsigned char *)dst, dstSize, olen, src, len) == 0;
}

bool dashSecBase64Decode(uint8_t *dst, size_t dstSize, size_t *olen, const char *src, size_t len) {
    return mbedtls_base64_decode(dst, dstSize, olen, (const unsigned char *)src, len) == 0;
}

int dashSecHkdfSha256(const uint8_t *salt, size_t saltLen, const uint8_t *ikm, size_t ikmLen, const uint8_t *info,
                      size_t infoLen, uint8_t *out, size_t outLen) {
    return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, saltLen, ikm, ikmLen, info, infoLen, out,
                        outLen);
}

int dashSecHmacSha256(const uint8_t *key, size_t keyLen, const uint8_t *data, size_t dataLen,
                      uint8_t out[DASH_SEC_SHA256_LEN]) {
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, keyLen, data, dataLen, out);
}

int dashSecX25519(const uint8_t *fixedPrivate, const uint8_t peerPub[DASH_SEC_X25519_LEN],
                  uint8_t myPub[DASH_SEC_X25519_LEN], uint8_t shared[DASH_SEC_X25519_LEN]) {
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
        ret = mbedtls_mpi_read_binary_le(&d, fixedPrivate, DASH_SEC_X25519_LEN);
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
                                             DASH_SEC_X25519_LEN);
        if ((ret == 0) && (olen != DASH_SEC_X25519_LEN)) {
            ret = -1;
        }
    }
    if (ret == 0) {
        ret = mbedtls_ecp_point_read_binary(&grp, &peer, peerPub, DASH_SEC_X25519_LEN); // Masks the top bit
    }
    if (ret == 0) {
        ret = mbedtls_ecdh_compute_shared(&grp, &z, &peer, &d, rngCallback, nullptr);
    }
    if (ret == 0) {
        ret = mbedtls_mpi_write_binary_le(&z, shared, DASH_SEC_X25519_LEN);
    }

    mbedtls_ecp_point_free(&peer);
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&z);
    mbedtls_mpi_free(&d); // Wipes it
    mbedtls_ecp_group_free(&grp);
    return ret;
}

int dashSecAesGcmEncrypt(const uint8_t key[DASH_SEC_AES256_KEY_LEN], const uint8_t *nonce, size_t nonceLen,
                         const uint8_t *aad, size_t aadLen, const uint8_t *in, size_t len, uint8_t *out, uint8_t *tag,
                         size_t tagLen) {
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int ret = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, DASH_SEC_AES256_KEY_LEN * 8);
    if (ret == 0) {
        ret = mbedtls_gcm_crypt_and_tag(&ctx, MBEDTLS_GCM_ENCRYPT, len, nonce, nonceLen, aad, aadLen, in, out, tagLen,
                                        tag);
    }
    mbedtls_gcm_free(&ctx); // Wipes the key schedule
    return ret;
}

int dashSecAesGcmDecrypt(const uint8_t key[DASH_SEC_AES256_KEY_LEN], const uint8_t *nonce, size_t nonceLen,
                         const uint8_t *aad, size_t aadLen, const uint8_t *tag, size_t tagLen, const uint8_t *in,
                         size_t len, uint8_t *out) {
    mbedtls_gcm_context ctx;
    mbedtls_gcm_init(&ctx);
    int ret = mbedtls_gcm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, DASH_SEC_AES256_KEY_LEN * 8);
    if (ret == 0) {
        ret = mbedtls_gcm_auth_decrypt(&ctx, len, nonce, nonceLen, aad, aadLen, tag, tagLen, in, out);
    }
    mbedtls_gcm_free(&ctx); // Wipes the key schedule
    return ret;
}

#endif // ARDUINO_ARCH_ESP8266
