/*
 * Ported from esp-idf-dashio: sec/host_test/test_main.cpp @ 3cec585
 * Changes: none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * Host tests for the session security (sec/dashio_security.cpp) and the S2 key store (sec/dashio_sec_keys.cpp),
 * with ESP-IDF's mbedTLS. Run with run.sh.
 *
 * The protocol is checked against the test vectors in the DashIO BLE security spec (section 9), as zephyr-dashio's
 * tests/security_host does: the device side is driven with the spec's fixed private key and nonce, and the app's
 * messages come from the spec. Then S2's alternative passwords, TCP's rekey (the keys in use stay until the new
 * tag), long messages, TCP's message rules, and the key store: announcing, promotion, rotation, the clock, a failed
 * save, a corrupt store, clearing.
 */

#include "dashio_sec_keys.hpp"
#include "dashio_security.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mbedtls/base64.h"
#include "mbedtls/md.h"

SecKeyStore *dashSecKeysDefaultStore() {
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

void hex(const char *h, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        sscanf(h + 2 * i, "%2hhx", &out[i]);
    }
}

// What the app sends as SEC TAG: HMAC-SHA256(k_confirm, pubI || pubR || nonceI || nonceR), base64
std::string appTag(const DashSecSession &s) {
    uint8_t transcript[96], mac[32];
    memcpy(transcript, s.initiatorPub, 32);
    memcpy(transcript + 32, s.responderPub, 32);
    memcpy(transcript + 64, s.initiatorNonce, 16);
    memcpy(transcript + 80, s.responderNonce, 16);
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), s.confirmKey, 32, transcript, sizeof(transcript),
                    mac);
    char out[45];
    size_t olen = 0;
    mbedtls_base64_encode((unsigned char *)out, sizeof(out), &olen, mac, sizeof(mac));
    return std::string(out, olen);
}

// The app's side of a session: the device's keys swapped
DashSecSession mirror(const DashSecSession &s) {
    DashSecSession app = s;
    memcpy(app.txKey, s.rxKey, 32);
    memcpy(app.rxKey, s.txKey, 32);
    app.txCounter = s.rxCounter;
    app.rxCounter = s.txCounter;
    return app;
}

// The fields of an ENC message: device ID, counter, GCM tag, ciphertext
bool encFields(const std::string &enc, std::string f[4]) {
    if ((enc.size() < 2) || (enc[0] != '\t') || (enc.back() != '\n')) {
        return false;
    }
    std::vector<std::string> parts;
    std::string body = enc.substr(1, enc.size() - 2); // "<id>\tENC\t<counter>\t<tag>\t<cipher>"
    size_t start = 0;
    while (true) {
        size_t tab = body.find('\t', start);
        parts.push_back(body.substr(start, (tab == std::string::npos) ? std::string::npos : tab - start));
        if (tab == std::string::npos) {
            break;
        }
        start = tab + 1;
    }
    if ((parts.size() != 5) || (parts[1] != "ENC")) {
        return false;
    }
    f[0] = parts[0];
    f[1] = parts[2];
    f[2] = parts[3];
    f[3] = parts[4];
    return true;
}

const char *NONCE_I = "QEFCQ0RFRkdISUpLTE1OTw==";
const char *PUB_I = "B6N8vBQgk8i3VdwbEOhstCY3StFqqFPtC9/AsrhtHHw=";
const char *SPEC_TAG = "D7F64eNhS6fbpipod9Ku0UtkQ6NRHHRSpoyL8uvteG4=";
const uint8_t *PW = (const uint8_t *)DASH_SEC_DEFAULT_KEY;

uint8_t devPriv[32], devNonce[16];

void testSpecVectors() {
    uint8_t kI2R[32], kR2I[32], kConf[32];
    hex("8182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9fa0", devPriv, 32);
    hex("505152535455565758595a5b5c5d5e5f", devNonce, 16);
    hex("4fcbbdd9c81c20cd0098113c015b3b5ef71dc3a9127571aed6c9ba8ff37adafe", kI2R, 32);
    hex("b71e3a743f69b1728328a0d7e47cc012a18d2083c2f3474b7288c253ad41d07e", kR2I, 32);
    hex("19d0ab15525e6c223d06ea71178a7d8c649336ed209b122319ec8325b53ed88a", kConf, 32);

    DashSecSession s;
    std::string n64, p64, out;

    // Malformed CONNECTs
    CHECK(s.responderConnect("short", "QEFC", PW, DASH_SEC_DEFAULT_KEY_LEN, false, n64, p64) == -EINVAL);
    CHECK(s.responderConnect("!!!!!!!!!!!!!!!!!!!!!!!!", PUB_I, PW, DASH_SEC_DEFAULT_KEY_LEN, false, n64, p64) ==
          -EINVAL);

    // The handshake, with the spec's vectors
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, DASH_SEC_DEFAULT_KEY_LEN, false, devPriv, devNonce, n64, p64) ==
          0);
    CHECK(n64 == "UFFSU1RVVldYWVpbXF1eXw==");
    CHECK(p64 == "iDGGuAC0HVzwQpaV2ps8xPMo680YSm5IL6V4wQPwbHc=");
    CHECK(memcmp(s.rxKey, kI2R, 32) == 0);
    CHECK(memcmp(s.txKey, kR2I, 32) == 0);
    CHECK(memcmp(s.confirmKey, kConf, 32) == 0);
    CHECK(s.hasKeys() && !s.isAuthenticated());
    CHECK(s.verifyTag(SPEC_TAG));
    CHECK(s.isAuthenticated());

    // App to device ENC, then the same again (a replay)
    CHECK(s.decryptMessage("AA:BB:CC:DD:EE:FF", "0", "WZt/TqRSzY/PQp8Qt1Yn5g==", "dMQILxpYQyRoUqYHOvh56S+BmXMGJw==",
                           DASH_SEC_BLE_MAX_PLAINTEXT, out) == 0);
    CHECK(out == "\tAA:BB:CC:DD:EE:FF\tWIFI\tMySSID\tMyPassword\n");
    CHECK(s.decryptMessage("AA:BB:CC:DD:EE:FF", "0", "WZt/TqRSzY/PQp8Qt1Yn5g==", "dMQILxpYQyRoUqYHOvh56S+BmXMGJw==",
                           DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EALREADY);

    // Device to app ENC
    const std::string m = "\tAA:BB:CC:DD:EE:FF\tWIFI\n";
    CHECK(s.encryptMessage(m.data(), m.size(), DASH_SEC_BLE_MAX_PLAINTEXT, out) == 0);
    CHECK(out == "\tAA:BB:CC:DD:EE:FF\tENC\t0\tJNAuplNPKbs5WVFBXjhXaQ==\trtJu/A==\n");
    CHECK(s.txCounter == 1);

    // A round trip through the app's mirrored session, at BLE's 200-byte limit; a gap in the counter is allowed
    DashSecSession app = mirror(s);
    app.txCounter = 5;
    std::string big = "\tDEV1\t" + std::string(200, 'x') + "\n";
    std::string enc, f[4];
    CHECK(app.encryptMessage(big.data(), big.size(), DASH_SEC_BLE_MAX_PLAINTEXT, enc) == 0);
    CHECK(encFields(enc, f) && (f[1] == "5"));
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == 0);
    CHECK(out == big);
    CHECK(s.rxCounter == 6);
    std::string tooBig = "\tDEV1\t" + std::string(201, 'x') + "\n";
    CHECK(app.encryptMessage(tooBig.data(), tooBig.size(), DASH_SEC_BLE_MAX_PLAINTEXT, enc) == -EMSGSIZE);

    // Tampering: another device's ID (the AAD), a changed character, malformed counters
    CHECK(app.encryptMessage(big.data(), big.size(), DASH_SEC_BLE_MAX_PLAINTEXT, enc) == 0);
    CHECK(encFields(enc, f));
    CHECK(s.decryptMessage("DEV2", f[1], f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EBADMSG);
    std::string changed = f[3];
    changed[10] = (changed[10] == 'A') ? 'B' : 'A';
    CHECK(s.decryptMessage(f[0], f[1], f[2], changed, DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EBADMSG);
    CHECK(s.decryptMessage(f[0], "12x", f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);
    CHECK(s.decryptMessage(f[0], "", f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);
    CHECK(s.decryptMessage(f[0], "99999999999999999999", f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);
    CHECK(s.decryptMessage(f[0], f[1], "short", f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], 100, out) == -EMSGSIZE);
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], DASH_SEC_BLE_MAX_PLAINTEXT, out) == 0); // Unharmed by all that

    // Malformed messages to encrypt
    CHECK(s.encryptMessage("WIFI\n", 5, DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);
    CHECK(s.encryptMessage("\tNOTAB", 6, DASH_SEC_BLE_MAX_PLAINTEXT, out) == -EINVAL);

    // A wrong tag: reset, and nothing to encrypt with
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, false, devPriv, devNonce, n64, p64) == 0);
    CHECK(!s.verifyTag("E7F64eNhS6fbpipod9Ku0UtkQ6NRHHRSpoyL8uvteG4="));
    CHECK((s.authState == DashSecAuth::AUTH_FAIL) && !s.keysReady);
    CHECK(s.encryptMessage(m.data(), m.size(), DASH_SEC_BLE_MAX_PLAINTEXT, out) == -ENOTCONN);
    CHECK(!s.verifyTag(SPEC_TAG)); // No handshake: nothing to check it against

    // A wrong password: the tag doesn't verify
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, (const uint8_t *)"WRONG", 5, false, devPriv, devNonce, n64, p64) ==
          0);
    CHECK(!s.verifyTag(SPEC_TAG));

    // A random key pair and nonce
    CHECK(s.responderConnect(NONCE_I, PUB_I, PW, 11, false, n64, p64) == 0);
    CHECK((n64.size() == 24) && (p64.size() == 44) && (p64 != "iDGGuAC0HVzwQpaV2ps8xPMo680YSm5IL6V4wQPwbHc="));
    std::string n64b, p64b;
    CHECK(s.responderConnect(NONCE_I, PUB_I, PW, 11, false, n64b, p64b) == 0);
    CHECK((n64b != n64) && (p64b != p64));
}

void testAlternativePasswords() {
    // S2: a tag made with an alternative password is accepted, and its keys used
    const char *prev = "cHJldmlvdXMta2V5LXByZXZpb3VzLWtleS1wcmV2aW91cw==";
    const char *pend = "cGVuZGluZy1rZXktcGVuZGluZy1rZXktcGVuZGluZy1rZQ==";
    std::string n64, p64;
    DashSecSession want, s;
    CHECK(want.responderConnectFixed(NONCE_I, PUB_I, (const uint8_t *)pend, strlen(pend), false, devPriv, devNonce,
                                     n64, p64) == 0);
    std::string tag = appTag(want);

    DashSecPassword alts[] = {{(const uint8_t *)prev, strlen(prev)}, {(const uint8_t *)pend, strlen(pend)}};
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, (const uint8_t *)"current-key", 11, false, devPriv, devNonce, n64,
                                  p64) == 0);
    CHECK(memcmp(s.txKey, want.txKey, 32) != 0);
    CHECK(!s.verifyTag(tag, alts, 1)); // The previous key only: no match
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, (const uint8_t *)"current-key", 11, false, devPriv, devNonce, n64,
                                  p64) == 0);
    CHECK(s.verifyTag(tag, alts, 2));
    CHECK(s.isAuthenticated());
    CHECK((memcmp(s.txKey, want.txKey, 32) == 0) && (memcmp(s.rxKey, want.rxKey, 32) == 0));

    // A repeated tag still verifies, and leaves the keys and counters
    s.txCounter = 3;
    CHECK(s.verifyTag(tag, alts, 2));
    CHECK((s.txCounter == 3) && (memcmp(s.txKey, want.txKey, 32) == 0));
    static const uint8_t zeros[32] = {};
    CHECK(memcmp(s.shared, zeros, 32) == 0); // The shared secret is wiped once the tag is verified

    // The primary password still wins when the tag was made with it
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, (const uint8_t *)pend, strlen(pend), false, devPriv, devNonce, n64,
                                  p64) == 0);
    CHECK(s.verifyTag(tag, alts, 1));
}

void testTcpRekey() {
    // TCP: an authenticated session keeps its keys until the new handshake's tag
    std::string n64, p64, out;
    const std::string m = "\tAA:BB:CC:DD:EE:FF\tWIFI\n";
    uint8_t nonce2[16];
    memset(nonce2, 0x77, sizeof(nonce2));
    DashSecSession s, want;

    // Not authenticated: as a CONNECT, the keys in use at once
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, devNonce, n64, p64) == 0);
    CHECK(s.keysReady && !s.rekeying && !s.isAuthenticated());
    CHECK(s.verifyTag(SPEC_TAG));
    CHECK((s.encryptMessage(m.data(), m.size(), 4096, out) == 0) && (s.txCounter == 1));

    uint8_t oldTx[32], oldRx[32];
    memcpy(oldTx, s.txKey, 32);
    memcpy(oldRx, s.rxKey, 32);
    CHECK(want.responderConnectFixed(NONCE_I, PUB_I, PW, 11, false, devPriv, nonce2, n64, p64) == 0);
    std::string tag = appTag(want);

    // Authenticated: the old keys and counters stay through the handshake, both ways
    DashSecSession app = mirror(s);
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, nonce2, n64, p64) == 0);
    CHECK(s.rekeying && s.isAuthenticated());
    CHECK((memcmp(s.txKey, oldTx, 32) == 0) && (memcmp(s.rxKey, oldRx, 32) == 0));
    CHECK((s.encryptMessage(m.data(), m.size(), 4096, out) == 0) && (s.txCounter == 2));
    std::string enc, f[4];
    CHECK(app.encryptMessage(m.data(), m.size(), 4096, enc) == 0 && encFields(enc, f));
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], 4096, out) == 0); // An ENC sent before the app's SEC TAG
    CHECK(s.verifyTag(tag));
    CHECK(s.isAuthenticated() && !s.rekeying && (s.txCounter == 0) && (s.rxCounter == 0));
    CHECK((memcmp(s.txKey, want.txKey, 32) == 0) && (memcmp(s.rxKey, want.rxKey, 32) == 0));
    CHECK(app.encryptMessage(m.data(), m.size(), 4096, enc) == 0 && encFields(enc, f));
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], 4096, out) == -EBADMSG); // The old key after the switch

    // A wrong tag on a rekey ends the session
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, devNonce, n64, p64) == 0);
    CHECK(!s.verifyTag(tag));
    CHECK((s.authState == DashSecAuth::AUTH_FAIL) && !s.keysReady);

    // So does a bad CONNECT
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, nonce2, n64, p64) == 0);
    CHECK(s.verifyTag(tag));
    CHECK(s.responderConnect("short", PUB_I, PW, 11, true, n64, p64) == -EINVAL);
    CHECK(!s.isAuthenticated() && !s.keysReady);
}

void testLongMessages() {
    // TCP: no 200-byte limit. An OTA push chunk is 16 KB of base64
    const size_t LEN = 17000;
    std::string n64, p64, out, enc, f[4];
    DashSecSession s;
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, devNonce, n64, p64) == 0);
    CHECK(s.verifyTag(SPEC_TAG));
    DashSecSession app = mirror(s);

    std::string longMsg = "\tDEV1\t";
    for (size_t i = 0; i < LEN; i++) {
        longMsg += (char)('a' + i % 26);
    }
    longMsg += "\n";
    CHECK(app.encryptMessage(longMsg.data(), longMsg.size(), LEN, enc) == 0);
    CHECK(encFields(enc, f));
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], LEN, out) == 0);
    CHECK(out == longMsg);
    CHECK(app.encryptMessage(longMsg.data(), longMsg.size(), LEN - 1, enc) == -EMSGSIZE);
    CHECK(app.encryptMessage(longMsg.data(), longMsg.size(), LEN, enc) == 0 && encFields(enc, f));
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], LEN - 1, out) == -EMSGSIZE);
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], LEN, out) == 0);

    // An empty plaintext
    const std::string empty = "\tDEV1\t\n";
    CHECK(app.encryptMessage(empty.data(), empty.size(), LEN, enc) == 0 && encFields(enc, f) && f[3].empty());
    CHECK(s.decryptMessage(f[0], f[1], f[2], f[3], LEN, out) == 0 && (out == empty));
}

void testTcpRules() {
    CHECK(dashSecMessageControl("\tWHO\n", 5) == "WHO");
    std::string who = "\tDEV1\tWHO\tType\tName\t#1\tS1\n";
    CHECK(dashSecMessageControl(who.data(), who.size()) == "WHO");
    std::string status = "\tDEV1\tSTATUS\n";
    CHECK(dashSecMessageControl(status.data(), status.size()) == "STATUS");
    CHECK(dashSecMessageControl("nothing", 7) == "");

    CHECK(dashSecTcpIncoming("WHO") == DashSecTcpAction::HANDLE);
    CHECK(dashSecTcpIncoming("CONNECT") == DashSecTcpAction::CONNECT);
    CHECK(dashSecTcpIncoming("SEC") == DashSecTcpAction::SEC);
    CHECK(dashSecTcpIncoming("ENC") == DashSecTcpAction::DECRYPT);
    CHECK(dashSecTcpIncoming("STATUS") == DashSecTcpAction::DROP);
    CHECK(dashSecTcpIncoming("WIFI") == DashSecTcpAction::DROP);
    CHECK(dashSecTcpIncoming("") == DashSecTcpAction::DROP);
    CHECK(!dashSecTcpDecryptedAllowed("CONNECT") && !dashSecTcpDecryptedAllowed("SEC") &&
          !dashSecTcpDecryptedAllowed("ENC"));
    CHECK(dashSecTcpDecryptedAllowed("WHO") && dashSecTcpDecryptedAllowed("STATUS") &&
          dashSecTcpDecryptedAllowed("DATA"));

    // Not authenticated: only WHO goes, in plain text
    DashSecSession s;
    std::string several = "\tDEV1\tDIAL\tD1\t3.5\n" + who + "\tDEV1\tTEXT\tT1\thi\n";
    CHECK(dashSecTcpOutgoing(s, several, 4096) == who);

    // Authenticated: each message encrypted on its own, in order, each decrypting to the message
    std::string n64, p64, out, f[4];
    CHECK(s.responderConnectFixed(NONCE_I, PUB_I, PW, 11, true, devPriv, devNonce, n64, p64) == 0);
    CHECK(s.verifyTag(SPEC_TAG));
    DashSecSession app = mirror(s);
    int skipped = 0;
    std::string wire = dashSecTcpOutgoing(s, several + "\tDEV1\tTEXT\tT2\t" + std::string(300, 'y') + "\n", 100,
                                          &skipped);
    CHECK(skipped == 1); // Over the limit: left out, never sent in plain text
    CHECK(wire.find("DIAL") == std::string::npos && wire.find("WHO") == std::string::npos);
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < wire.size()) {
        size_t end = wire.find('\n', start);
        lines.push_back(wire.substr(start, end - start + 1));
        start = end + 1;
    }
    CHECK(lines.size() == 3);
    const char *expected[] = {"\tDEV1\tDIAL\tD1\t3.5\n", who.c_str(), "\tDEV1\tTEXT\tT1\thi\n"};
    for (size_t i = 0; (i < lines.size()) && (i < 3); i++) {
        CHECK(encFields(lines[i], f) && (f[1] == std::to_string(i)));
        CHECK(app.decryptMessage(f[0], f[1], f[2], f[3], 4096, out) == 0 && (out == expected[i]));
    }
    // A last message without its newline is still sent
    wire = dashSecTcpOutgoing(s, "\tDEV1\tDIAL\tD1\t4", 4096);
    CHECK(encFields(wire, f) && app.decryptMessage(f[0], f[1], f[2], f[3], 4096, out) == 0 &&
          (out == "\tDEV1\tDIAL\tD1\t4\n"));
}

// ---- The S2 key store ----

class RamStore : public SecKeyStore {
public:
    std::vector<uint8_t> blob;
    bool has = false;
    bool failSave = false;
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
        return true;
    }
    bool erase() override {
        blob.clear();
        has = false;
        return true;
    }
};

// The key in "\tDEV1\tSEC\tKEY\t<44 characters>\n", or ""
std::string announcedKey(const std::string &message) {
    const std::string prefix = "\tDEV1\tSEC\tKEY\t";
    if ((message.compare(0, prefix.size(), prefix) != 0) ||
        (message.size() != prefix.size() + DASH_SEC_KEY_STR_LEN + 1) || (message.back() != '\n')) {
        return "";
    }
    return message.substr(prefix.size(), DASH_SEC_KEY_STR_LEN);
}

void testKeys() {
    RamStore store;
    const time_t day = 24 * 60 * 60;
    time_t now = 1760000000;
    DashSecKeys::KeySet ks;
    auto reboot = [&store]() { DashSecKeys::init(&store, 3); };
    reboot();

    // A new device: S1 until a key is confirmed
    CHECK(!DashSecKeys::s2Active());
    CHECK(!DashSecKeys::get(ks));

    // The first login makes a key and announces it
    std::string k1 = announcedKey(DashSecKeys::onServerLogin("DEV1", now));
    CHECK(k1.size() == DASH_SEC_KEY_STR_LEN);
    CHECK(!DashSecKeys::s2Active());

    // Not confirmed yet: the same key again, also after a reboot
    CHECK(announcedKey(DashSecKeys::onServerLogin("DEV1", now)) == k1);
    reboot();
    CHECK(announcedKey(DashSecKeys::onServerLogin("DEV1", now)) == k1);

    // An echo that doesn't match is ignored; the matching one promotes the key
    CHECK(!DashSecKeys::onServerKey("bm90LXRoZS1yaWdodC1rZXktbm90LXRoZS1yaWdodC1rZXk=", now));
    CHECK(!DashSecKeys::s2Active());
    CHECK(DashSecKeys::onServerKey(k1, now));
    CHECK(DashSecKeys::s2Active());
    CHECK(DashSecKeys::get(ks) && (ks.primary == k1) && (ks.numAlts == 0));
    reboot();
    CHECK(DashSecKeys::s2Active());

    // Before the interval: nothing announced
    now += 3 * day - 1;
    CHECK(DashSecKeys::onServerLogin("DEV1", now).empty());

    // The interval reached: a new pending key, taken beside the current one
    now += 1;
    std::string k2 = announcedKey(DashSecKeys::onServerLogin("DEV1", now));
    CHECK((k2.size() == DASH_SEC_KEY_STR_LEN) && (k2 != k1));
    CHECK(DashSecKeys::get(ks) && (ks.primary == k1) && (ks.numAlts == 1) && (ks.alts[0] == k2));

    // A repeated echo of the old key changes nothing
    CHECK(!DashSecKeys::onServerKey(k1, now));
    CHECK(DashSecKeys::get(ks) && (ks.primary == k1));

    // Confirmed: the current key is the new one, the previous the old one
    CHECK(DashSecKeys::onServerKey(k2, now));
    CHECK(DashSecKeys::get(ks) && (ks.primary == k2) && (ks.numAlts == 1) && (ks.alts[0] == k1));

    // Confirmed while the clock wasn't set: the interval starts when it is
    now += 3 * day;
    std::string k3 = announcedKey(DashSecKeys::onServerLogin("DEV1", now));
    CHECK(k3.size() == DASH_SEC_KEY_STR_LEN);
    time_t realNow = now;
    CHECK(DashSecKeys::onServerKey(k3, 1000)); // The clock lost
    CHECK(DashSecKeys::get(ks) && (ks.primary == k3) && (ks.alts[0] == k2));
    CHECK(DashSecKeys::onServerLogin("DEV1", realNow + 10 * day).empty()); // Set again long after: it starts now
    CHECK(DashSecKeys::onServerLogin("DEV1", realNow + 13 * day - 1).empty());
    CHECK(DashSecKeys::onServerLogin("DEV1", 500).empty()); // With no clock, nothing rotates
    std::string k4 = announcedKey(DashSecKeys::onServerLogin("DEV1", realNow + 13 * day));
    CHECK(k4.size() == DASH_SEC_KEY_STR_LEN);
    CHECK(DashSecKeys::onServerKey(k4, realNow + 13 * day));

    // A key that can't be saved is never announced, and a promotion that can't be saved is undone
    store.failSave = true;
    CHECK(DashSecKeys::onServerLogin("DEV1", realNow + 20 * day).empty());
    store.failSave = false;
    std::string k5 = announcedKey(DashSecKeys::onServerLogin("DEV1", realNow + 20 * day));
    CHECK(k5.size() == DASH_SEC_KEY_STR_LEN);
    store.failSave = true;
    CHECK(!DashSecKeys::onServerKey(k5, realNow + 20 * day));
    store.failSave = false;
    CHECK(DashSecKeys::get(ks) && (ks.primary == k4) && (ks.numAlts == 2) && (ks.alts[1] == k5));
    CHECK(announcedKey(DashSecKeys::onServerLogin("DEV1", realNow + 20 * day)) == k5);

    // A store that isn't understood is discarded
    store.blob.resize(10);
    reboot();
    CHECK(!DashSecKeys::s2Active());

    // Clearing goes back to S1, also after a reboot
    std::string k6 = announcedKey(DashSecKeys::onServerLogin("DEV1", now));
    CHECK(DashSecKeys::onServerKey(k6, now));
    CHECK(DashSecKeys::s2Active());
    CHECK(DashSecKeys::clear() && !DashSecKeys::s2Active());
    reboot();
    CHECK(!DashSecKeys::s2Active() && !store.has);
    ks.wipe();
}

} // namespace

int main() {
    testSpecVectors();
    testAlternativePasswords();
    testTcpRekey();
    testLongMessages();
    testTcpRules();
    testKeys();
    printf("%s: %d checks, %d failed\n", failures ? "FAILED" : "PASSED", checks, failures);
    return failures != 0;
}
