/*
 * Ported from esp-idf-dashio: cert/include/dashio_cert_crypto.hpp @ d000d56
 * Changes: none (moved beside its .cpp).
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * dashio_cert_crypto.hpp
 *
 * The cryptography and the lock the certificate store (dashio_cert.cpp) uses, as plain functions. They're the only
 * crypto and threading that file calls, so a platform without mbedTLS, or with its key in a secure element, supplies
 * its own version of these and copies the rest of cert/ unchanged. This library's version is cert_crypto_mbedtls.cpp;
 * a build links exactly one. The signing request (CSR) is built in dashio_cert.cpp from dashCertPublicKey() and
 * dashCertSign(), so every platform shares it.
 *
 * A key is opaque bytes that only these functions read: the private key itself (SEC1 DER, in this library's
 * version), or a reference to a key that never leaves a secure element. The store keeps those bytes, and gives them
 * to the platform's TLS login (DashCert::getLogin()).
 */

#ifndef DASHIO_CERT_CRYPTO_HPP
#define DASHIO_CERT_CRYPTO_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

constexpr size_t DASH_CERT_P256_PUBLIC_LEN = 65; // A P-256 public key: 0x04, then X and Y, 32 bytes each

// What the store needs from a certificate
struct DashCertParsed {
    std::vector<uint8_t> publicKey; // DASH_CERT_P256_PUBLIC_LEN bytes; empty if the key isn't P-256 (a CA can be RSA)
    std::string commonName;         // The subject's CN; empty if there's none
    std::vector<uint8_t> serial;    // The serial number as it's encoded (big endian, maybe a leading zero)
    int64_t notAfter = 0;           // The expiry, epoch seconds (UTC)
};

// Starts the random generator or whatever else the functions need. False if it can't
bool dashCertCryptoInit();

// Wipes a buffer in a way the compiler can't drop
void dashCertZero(void *buf, size_t len);

// Makes a P-256 key pair, and gives the opaque bytes the other functions take for it
bool dashCertMakeKey(std::vector<uint8_t> &key);

// The public key of a key from dashCertMakeKey()
bool dashCertPublicKey(const std::vector<uint8_t> &key, uint8_t publicKey[DASH_CERT_P256_PUBLIC_LEN]);

// ECDSA with SHA-256 over data, with a key from dashCertMakeKey(); the signature DER encoded (an Ecdsa-Sig-Value)
bool dashCertSign(const std::vector<uint8_t> &key, const uint8_t *data, size_t len, std::vector<uint8_t> &signature);

// Reads a certificate, DER. False if it doesn't parse
bool dashCertParse(const std::vector<uint8_t> &der, DashCertParsed &parsed);

// Base64 (RFC 4648, padded, no line breaks). Decode checks the input and gives false if it's invalid
std::string dashCertBase64Encode(const std::vector<uint8_t> &data);
bool dashCertBase64Decode(const std::string &text, std::vector<uint8_t> &data);

// The store's one lock, around every DashCert function. Not recursive: a holder never takes it again
void dashCertLock();
void dashCertUnlock();

// Holds the lock for its scope
class DashCertLockGuard {
public:
    DashCertLockGuard() { dashCertLock(); }
    ~DashCertLockGuard() { dashCertUnlock(); }
    DashCertLockGuard(const DashCertLockGuard &) = delete;
    DashCertLockGuard &operator=(const DashCertLockGuard &) = delete;
};

#endif
