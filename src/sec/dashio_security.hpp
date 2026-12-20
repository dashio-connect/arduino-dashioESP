/*
 * Ported from esp-idf-dashio: sec/include/dashio_security.hpp @ 3cec585
 * Changes: none (moved beside its .cpp).
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * dashio_security.hpp
 *
 * DashIO session security, the device (responder) side, compatible with the Dash app: S1 and S2 over BLE and TCP.
 * A port of zephyr-dashio's src/security/dashio_security.c onto mbedTLS. Nothing here includes the rest of the
 * library or ESP-IDF, so sec/host_test builds it alone.
 *
 * Handshake (app = initiator, device = responder):
 *   app -> \t<id>\tCONNECT\t<nonceI_b64>\t<pubI_b64>\n
 *   dev -> \t<id>\tCONNECT\t<nonceR_b64>\t<pubR_b64>\n     (responderConnect)
 *   app -> \t<id>\tSEC\tTAG\t<tag_b64>\n                    (verifyTag)
 *   dev -> \t<id>\tSEC\tTAG\tSUCCESS\n or FAIL
 * then either side may send
 *   \t<id>\tENC\t<counter>\t<gcmTag_b64>\t<cipher_b64>\n  (encryptMessage, decryptMessage)
 *
 * Keys: X25519 ECDH, HKDF-SHA256 (salt = nonceI || nonceR, ikm = shared || password), HMAC-SHA256 key confirmation
 * over pubI || pubR || nonceI || nonceR, AES-256-GCM with nonce = 4 zero bytes || 64-bit big-endian counter,
 * AAD = "\t<id>\tENC\t\n". The plaintext is the message after "\t<id>\t", without its newline.
 *
 * Every function takes one lock, so a session can be used by a connection's tasks at once.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

constexpr size_t DASH_SEC_NONCE_LEN = 16;
constexpr size_t DASH_SEC_PUB_KEY_LEN = 32;
constexpr size_t DASH_SEC_KEY_LEN = 32;
constexpr size_t DASH_SEC_NONCE_B64_LEN = 24;   // 16 bytes, base64 with padding
constexpr size_t DASH_SEC_PUB_KEY_B64_LEN = 44; // 32 bytes
constexpr size_t DASH_SEC_TAG_B64_LEN = 44;     // The 32-byte confirmation tag
constexpr size_t DASH_SEC_GCM_TAG_B64_LEN = 24; // The 16-byte GCM tag
constexpr size_t DASH_SEC_BLE_MAX_PLAINTEXT = 200; // BLE's limit. TCP sets its own (DashTCP)

// S1's password: 11 ASCII bytes, no terminator
#define DASH_SEC_DEFAULT_KEY "DDK56038471"
constexpr size_t DASH_SEC_DEFAULT_KEY_LEN = sizeof(DASH_SEC_DEFAULT_KEY) - 1;

// A password that may be bound into the key derivation
struct DashSecPassword {
    const uint8_t *password;
    size_t len;
};

enum class DashSecAuth : uint8_t {
    NOT_AUTH,
    AUTH_FAIL,
    AUTHENTICATED
};

// One client's session. Plain data (copyable, for the tests); the functions lock.
struct DashSecSession {
    DashSecAuth authState = DashSecAuth::NOT_AUTH;
    bool keysReady = false; // txKey and rxKey are set
    bool handshake = false; // From CONNECT until its SEC TAG
    bool rekeying = false;  // The handshake's keys replace the ones in use when its tag verifies
    uint8_t initiatorPub[DASH_SEC_PUB_KEY_LEN] = {};
    uint8_t responderPub[DASH_SEC_PUB_KEY_LEN] = {};
    uint8_t initiatorNonce[DASH_SEC_NONCE_LEN] = {};
    uint8_t responderNonce[DASH_SEC_NONCE_LEN] = {};
    uint8_t nextTxKey[DASH_SEC_KEY_LEN] = {}; // The handshake's keys, until its tag verifies
    uint8_t nextRxKey[DASH_SEC_KEY_LEN] = {};
    uint8_t confirmKey[DASH_SEC_KEY_LEN] = {};
    uint8_t shared[32] = {}; // The ECDH secret, kept only until the tag is verified (alternative passwords)
    // The keys in use, and their counters
    uint8_t txKey[DASH_SEC_KEY_LEN] = {};
    uint8_t rxKey[DASH_SEC_KEY_LEN] = {};
    uint64_t txCounter = 0;
    uint64_t rxCounter = 0;

    // Wipe every key and secret: on connect, on disconnect
    void reset();

    // A secure CONNECT: a new key pair and nonce, and the handshake's keys from them and the password.
    // keep false (BLE): the session starts afresh and uses the new keys at once (an ENC may come before the tag).
    // keep true (TCP): an authenticated session keeps its keys, and stays authenticated, until the new handshake's
    // tag verifies, which switches both directions to the new keys, counters from 0. One that isn't authenticated
    // starts afresh, as with keep false.
    // Returns 0, -EINVAL for a malformed nonce or key, or -EIO; on failure the session is reset, even a kept one.
    int responderConnect(const std::string &nonceB64, const std::string &pubB64, const uint8_t *password,
                         size_t passwordLen, bool keep, std::string &outNonceB64, std::string &outPubB64);

    // As responderConnect, with a fixed private key and nonce: the spec's test vectors
    int responderConnectFixed(const std::string &nonceB64, const std::string &pubB64, const uint8_t *password,
                              size_t passwordLen, bool keep, const uint8_t privateKey[32],
                              const uint8_t nonce[DASH_SEC_NONCE_LEN], std::string &outNonceB64,
                              std::string &outPubB64);

    // SEC TAG. Checked against the password given at CONNECT, then each alternative (S2: the previous and pending
    // keys), whose keys are then used. A repeated tag after the handshake is checked again. Success: authenticated.
    // Failure: the session is reset, AUTH_FAIL, and the app must CONNECT again.
    bool verifyTag(const std::string &tagB64, const DashSecPassword *alts = nullptr, size_t numAlts = 0);

    bool isAuthenticated() const;
    bool hasKeys() const;

    // One complete message "\t<id>\t<rest>\n" becomes "\t<id>\tENC\t<counter>\t<gcmTag>\t<cipher>\n", in out.
    // Returns 0, -ENOTCONN without keys, -EMSGSIZE if <rest> is over maxPlaintext, -EINVAL if malformed, -EIO.
    int encryptMessage(const char *message, size_t len, size_t maxPlaintext, std::string &out);

    // The fields of a received ENC; out gets "\t<deviceID>\t<plaintext>\n". Counters below the next expected one
    // are refused (replay). Returns 0, -ENOTCONN, -EALREADY (replay), -EINVAL (malformed), -EMSGSIZE (over
    // maxPlaintext), -EBADMSG (doesn't authenticate: a wrong key, tampering, another device's ID).
    int decryptMessage(const std::string &deviceID, const std::string &counter, const std::string &gcmTagB64,
                       const std::string &cipherB64, size_t maxPlaintext, std::string &out);
};

// Random bytes from a DRBG seeded once from the platform's entropy. False if it couldn't be seeded
bool dashSecRandom(uint8_t *out, size_t len);

// ---- TCP's rules: everything after the handshake is ENC, both ways (dashio-connect/dash#224) ----

// The control of a message, its second field ("\t<id>\t<control>\t..."), or "" if it has none
std::string dashSecMessageControl(const char *message, size_t len);

// What TCP does with a plain message from a client, by its control: WHO is answered whatever the session; CONNECT,
// SEC and ENC are the handshake's and the session's; anything else in plain text is dropped
enum class DashSecTcpAction {
    HANDLE,   // As any connection does: WHO
    CONNECT,  // A new handshake
    SEC,      // SEC TAG (SEC KEY is the Dash server's, and ignored)
    DECRYPT,  // ENC: decrypted if authenticated, else SEC ENC FAIL
    DROP
};
DashSecTcpAction dashSecTcpIncoming(const std::string &control);

// A decrypted message: CONNECT, SEC and ENC are never encrypted, so one inside ENC is dropped
bool dashSecTcpDecryptedAllowed(const std::string &control);

// What goes to a TCP client for an outgoing string, which may hold several messages: authenticated, each message
// encrypted on its own (one too long is left out, counted in skipped); not authenticated, only WHO, in plain text.
// The handshake's own replies are sent as they are, not through this.
std::string dashSecTcpOutgoing(DashSecSession &session, const std::string &messages, size_t maxPlaintext,
                               int *skipped = nullptr);
