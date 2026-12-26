/*
 * Ported from esp-idf-dashio: cert/dashio_cert.cpp @ 20e37fa
 * Changes: wrapped in #ifndef ARDUINO_ARCH_ESP8266 (the ESP8266 build compiles every file in src/); otherwise none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
#ifndef ARDUINO_ARCH_ESP8266

/*
 * dashio_cert.cpp
 *
 * The device's certificate store: see dashio_cert.hpp. A port of zephyr-dashio's
 * src/cert/dashio_cert.c. zephyr keeps the keys in PSA slots and the rest in settings; here all of
 * it is one blob in the store, written in one step, so a change is either saved whole or not at all.
 * Each change is made on a copy of the state (Stored), saved, and only then made the state in use.
 *
 * A renewal keeps the certificate it replaces, and its key, until the new one has logged in
 * (confirm()), so a new certificate the broker refuses can be rolled back (rollback()). A second
 * renewal before the first has been tried keeps the predecessor that has worked, as python-dashio
 * does (zephyr kept the untried one).
 *
 * The crypto and the lock are only through dashio_cert_crypto.hpp (cert_crypto_mbedtls.cpp here), so
 * another platform replaces that one file. A key is opaque bytes to this file. The signing request is
 * built here, DER by hand, from the public key and a signature.
 */

#include "dashio_cert.hpp"
#include "dashio_cert_crypto.hpp"
#include "dashio_server_ca.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "esp_log.h"

CertStore *dashCertDefaultStore(); // cert_store_nvs.cpp, or the host tests'

namespace {

    const char *TAG_CERT = "DashCert";

    const uint8_t BLOB_VERSION = 1;
    const size_t MAX_DER_LEN = 2048; // A certificate or CA: a P-256 one is about 500 bytes, an RSA 2048 one about 1000

    struct Stored {
        CertState state = CertState::PASSWORD;
        uint16_t lastError = 0;
        std::vector<uint8_t> key;     // The certificate's key (dashio_cert_crypto.hpp's opaque bytes)
        std::vector<uint8_t> newKey;  // A key made for a request, not yet certified
        std::vector<uint8_t> prevKey; // A renewal's predecessor's key, until the renewal has worked
        std::vector<uint8_t> crt;     // The certificate, DER
        std::vector<uint8_t> prevCrt; // A renewal's predecessor, until the renewal has worked
        std::vector<uint8_t> ca;      // An installed Server CA, DER; empty for the built-in one
    };

    // Made on first use rather than at start-up: a global with a constructor stays in every application that
    // links this file, even one that never calls it.
    Stored &st() {
        static Stored value;
        return value;
    }
    CertStore *store = nullptr;
    std::string &commonName() {
        static std::string value;
        return value;
    }
    uint32_t gen = 1;
    std::string &crtSerial() {
        static std::string value;
        return value;
    }
    int64_t crtNotAfter = 0;

    bool cryptoReady = false;

    void wipe(std::vector<uint8_t> &data) {
        if (!data.empty()) {
            dashCertZero(data.data(), data.size());
        }
        data.clear();
    }

    void wipeKeys(Stored &s) {
        wipe(s.key);
        wipe(s.newKey);
        wipe(s.prevKey);
    }

    // The blob: version, state, lastError (2 bytes), then each field as a 2-byte length and its bytes.
    // Little endian.
    void putField(std::vector<uint8_t> &blob, const std::vector<uint8_t> &field) {
        blob.push_back(field.size() & 0xFF);
        blob.push_back((field.size() >> 8) & 0xFF);
        blob.insert(blob.end(), field.begin(), field.end());
    }

    bool getField(const std::vector<uint8_t> &blob, size_t &at, std::vector<uint8_t> &field) {
        if (at + 2 > blob.size()) {
            return false;
        }
        size_t len = blob[at] | (blob[at + 1] << 8);
        at += 2;
        if (at + len > blob.size()) {
            return false;
        }
        field.assign(blob.begin() + at, blob.begin() + at + len);
        at += len;
        return true;
    }

    std::vector<uint8_t> serialise(const Stored &s) {
        std::vector<uint8_t> blob;
        blob.reserve(16 + s.key.size() + s.newKey.size() + s.prevKey.size() + s.crt.size() + s.prevCrt.size() + s.ca.size());
        blob.push_back(BLOB_VERSION);
        blob.push_back(static_cast<uint8_t>(s.state));
        blob.push_back(s.lastError & 0xFF);
        blob.push_back((s.lastError >> 8) & 0xFF);
        for (const auto *field : {&s.key, &s.newKey, &s.prevKey, &s.crt, &s.prevCrt, &s.ca}) {
            putField(blob, *field);
        }
        return blob;
    }

    bool deserialise(const std::vector<uint8_t> &blob, Stored &s) {
        if ((blob.size() < 4) || (blob[0] != BLOB_VERSION) || (blob[1] > static_cast<uint8_t>(CertState::CERT))) {
            return false;
        }
        s.state = static_cast<CertState>(blob[1]);
        s.lastError = blob[2] | (blob[3] << 8);
        size_t at = 4;
        for (auto *field : {&s.key, &s.newKey, &s.prevKey, &s.crt, &s.prevCrt, &s.ca}) {
            if (!getField(blob, at, *field)) {
                return false;
            }
        }
        return true;
    }

    // Whether a key (opaque bytes) is the one a certificate carries (its P-256 public key)
    bool keyMatches(const std::vector<uint8_t> &key, const std::vector<uint8_t> &crtPublic) {
        uint8_t keyPublic[DASH_CERT_P256_PUBLIC_LEN];
        return !key.empty() && (crtPublic.size() == sizeof(keyPublic)) && dashCertPublicKey(key, keyPublic) &&
               (memcmp(keyPublic, crtPublic.data(), sizeof(keyPublic)) == 0);
    }

    bool namesThisDevice(const DashCertParsed &crt) {
        return crt.commonName == commonName();
    }

    // The serial number in lowercase hex, without leading zeros, as the server writes it
    std::string formatSerial(const std::vector<uint8_t> &serial) {
        const uint8_t *p = serial.data();
        size_t n = serial.size();
        while ((n > 1) && (*p == 0)) {
            p++;
            n--;
        }
        std::string out;
        char hex[3];
        for (size_t i = 0; i < n; i++) {
            snprintf(hex, sizeof(hex), (i == 0) ? "%x" : "%02x", p[i]);
            out += hex;
        }
        return out;
    }

    void refreshCrtInfo() {
        crtSerial().clear();
        crtNotAfter = 0;
        DashCertParsed parsed;
        if (dashCertParse(st().crt, parsed)) {
            crtSerial() = formatSerial(parsed.serial);
            crtNotAfter = parsed.notAfter;
        }
    }

    // Save next and make it the state in use. On failure nothing changes.
    bool commit(Stored &next) {
        std::vector<uint8_t> blob = serialise(next);
        bool saved = (store != nullptr) && store->save(blob);
        wipe(blob); // It holds the keys
        if (!saved) {
            ESP_LOGE(TAG_CERT, "Can't save the certificate state");
            wipeKeys(next);
            return false;
        }
        bool loginChanged = (next.crt != st().crt) || (next.key != st().key) || (next.ca != st().ca) || (next.state != st().state);
        wipeKeys(st());
        st() = std::move(next);
        if (loginChanged) {
            gen++;
            refreshCrtInfo();
        }
        return true;
    }

    // DER: a tag, the length, then the content
    void appendDer(std::vector<uint8_t> &out, uint8_t tag, const std::vector<uint8_t> &content) {
        out.push_back(tag);
        size_t len = content.size();
        if (len < 0x80) {
            out.push_back(static_cast<uint8_t>(len));
        } else if (len <= 0xFF) {
            out.push_back(0x81);
            out.push_back(static_cast<uint8_t>(len));
        } else {
            out.push_back(0x82);
            out.push_back(static_cast<uint8_t>(len >> 8));
            out.push_back(static_cast<uint8_t>(len & 0xFF));
        }
        out.insert(out.end(), content.begin(), content.end());
    }

    std::vector<uint8_t> der(uint8_t tag, const std::vector<uint8_t> &content) {
        std::vector<uint8_t> out;
        appendDer(out, tag, content);
        return out;
    }

    // A BIT STRING of whole bytes: no unused bits
    std::vector<uint8_t> bitString(const uint8_t *data, size_t len) {
        std::vector<uint8_t> content(1, 0x00);
        content.insert(content.end(), data, data + len);
        return der(0x03, content);
    }

    const uint8_t DER_SEQUENCE = 0x30;
    const uint8_t DER_SET = 0x31;
    const uint8_t DER_UTF8_STRING = 0x0C;
    const uint8_t DER_ATTRIBUTES = 0xA0; // [0], the request's (empty) attributes
    // Plain arrays, not std::vectors: a vector here would be built at start-up, linking that code into every program
    // that has this file, certificates used or not (DashIO's Arduino libraries copy it, and keep unused features out)
    const uint8_t DER_VERSION_1[] = {0x02, 0x01, 0x00};
    const uint8_t OID_CN[] = {0x06, 0x03, 0x55, 0x04, 0x03};
    const uint8_t OID_EC_PUBLIC_KEY[] = {0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};
    const uint8_t OID_P256[] = {0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
    const uint8_t OID_ECDSA_SHA256[] = {0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02};

    template <size_t N> std::vector<uint8_t> bytes(const uint8_t (&array)[N]) {
        return std::vector<uint8_t>(array, array + N);
    }

    std::vector<uint8_t> concat(std::initializer_list<std::vector<uint8_t>> parts) {
        std::vector<uint8_t> out;
        for (const auto &part : parts) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }

    // A PKCS#10 request (RFC 2986) for CN=d-<device ID>, as mbedTLS's x509write_csr writes one: the CN a
    // UTF8String, no attributes, signed ECDSA with SHA-256
    bool writeRequest(const std::vector<uint8_t> &key, std::vector<uint8_t> &csrDer) {
        uint8_t publicKey[DASH_CERT_P256_PUBLIC_LEN];
        if (!dashCertPublicKey(key, publicKey)) {
            ESP_LOGE(TAG_CERT, "Can't load the key for the request");
            return false;
        }
        std::vector<uint8_t> cn(commonName().begin(), commonName().end());
        std::vector<uint8_t> subject = der(DER_SEQUENCE, der(DER_SET, der(DER_SEQUENCE, concat({bytes(OID_CN), der(DER_UTF8_STRING, cn)}))));
        std::vector<uint8_t> publicKeyInfo = der(DER_SEQUENCE, concat({der(DER_SEQUENCE, concat({bytes(OID_EC_PUBLIC_KEY), bytes(OID_P256)})),
                                                                     bitString(publicKey, sizeof(publicKey))}));
        std::vector<uint8_t> info = der(DER_SEQUENCE, concat({bytes(DER_VERSION_1), subject, publicKeyInfo, der(DER_ATTRIBUTES, {})}));
        std::vector<uint8_t> signature;
        if (!dashCertSign(key, info.data(), info.size(), signature)) {
            ESP_LOGE(TAG_CERT, "Can't sign the request");
            return false;
        }
        csrDer = der(DER_SEQUENCE, concat({info, der(DER_SEQUENCE, bytes(OID_ECDSA_SHA256)), bitString(signature.data(), signature.size())}));
        return true;
    }

} // namespace

DashCert::Error DashCert::init(const std::string &deviceID, CertStore *certStore) {
    DashCertLockGuard guard;
    if (!cryptoReady) {
        cryptoReady = dashCertCryptoInit();
    }
    if (!cryptoReady) {
        ESP_LOGE(TAG_CERT, "Can't start the random number generator");
        return CRT_NOT_SUPPORTED;
    }
    commonName() = "d-" + deviceID;
    store = (certStore != nullptr) ? certStore : dashCertDefaultStore();

    wipeKeys(st());
    st() = Stored();
    std::vector<uint8_t> blob;
    if ((store != nullptr) && store->load(blob)) {
        if (!deserialise(blob, st())) {
            ESP_LOGE(TAG_CERT, "The stored certificate state doesn't parse: starting again");
            wipeKeys(st());
            st() = Stored();
        }
    }
    wipe(blob);

    // A certificate that doesn't parse, doesn't name this device or isn't for the key can't log in
    if (!st().crt.empty()) {
        DashCertParsed parsed;
        if (!dashCertParse(st().crt, parsed) || !namesThisDevice(parsed) || !keyMatches(st().key, parsed.publicKey)) {
            ESP_LOGE(TAG_CERT, "The stored certificate can't be used: back to the password");
            st().crt.clear();
            wipe(st().key);
            st().prevCrt.clear();
            wipe(st().prevKey);
        }
    }
    if ((st().state != CertState::PASSWORD) && st().crt.empty()) {
        st().state = CertState::PASSWORD;
    }
    gen++;
    refreshCrtInfo();
    if (st().crt.empty()) {
        ESP_LOGI(TAG_CERT, "Certificate state %s", stateName(st().state));
    } else {
        ESP_LOGI(TAG_CERT, "Certificate state %s, serial %s, until %lld", stateName(st().state), crtSerial().c_str(), (long long)crtNotAfter);
    }
    return OK;
}

CertInfo DashCert::getInfo() {
    DashCertLockGuard guard;
    CertInfo info;
    info.state = st().state;
    info.hasKey = !st().key.empty() || !st().newKey.empty();
    info.hasCert = !st().crt.empty();
    if (info.hasCert) {
        info.serial = crtSerial();
        info.notAfter = crtNotAfter;
    }
    info.lastError = st().lastError;
    return info;
}

CertState DashCert::state() {
    DashCertLockGuard guard;
    return st().state;
}

const char *DashCert::stateName(CertState state) {
    switch (state) {
    case CertState::PENDING:
        return "PENDING";
    case CertState::CERT:
        return "CERT";
    default:
        return "PASSWORD";
    }
}

DashCert::Error DashCert::makeRequest(bool newKey, std::vector<uint8_t> &csrDer) {
    DashCertLockGuard guard;
    if (!cryptoReady) {
        return CRT_NOT_SUPPORTED;
    }
    Stored next = st();
    bool keyMade = false;
    if (newKey || (st().key.empty() && st().newKey.empty())) {
        if (!dashCertMakeKey(next.newKey)) {
            wipeKeys(next);
            return CRT_KEYGEN_ERR;
        }
        keyMade = true;
    }
    // An earlier request's key until its certificate arrives, else the one in use
    const std::vector<uint8_t> &key = next.newKey.empty() ? next.key : next.newKey;
    if (!writeRequest(key, csrDer)) {
        wipeKeys(next);
        return CRT_CSR_ERR;
    }
    if (keyMade) {
        if (!commit(next)) {
            csrDer.clear(); // The key it's for wasn't kept
            return CRT_STORE_ERR;
        }
    } else {
        wipeKeys(next);
    }
    return OK;
}

DashCert::Error DashCert::install(const std::vector<uint8_t> &crtDer, const std::vector<uint8_t> &caDer) {
    DashCertLockGuard guard;
    if ((crtDer.size() > MAX_DER_LEN) || (caDer.size() > MAX_DER_LEN)) {
        ESP_LOGW(TAG_CERT, "Certificate or CA too long");
        return CRT_INVALID;
    }
    DashCertParsed parsed;
    if (!dashCertParse(crtDer, parsed)) {
        ESP_LOGW(TAG_CERT, "Certificate doesn't parse");
        return CRT_INVALID;
    }
    if (!namesThisDevice(parsed)) {
        ESP_LOGW(TAG_CERT, "Certificate isn't for %s", commonName().c_str());
        return CRT_INVALID;
    }
    if (parsed.publicKey.empty()) { // Not a P-256 key
        return CRT_INVALID;
    }
    bool forNewKey = keyMatches(st().newKey, parsed.publicKey);
    if (!forNewKey && !keyMatches(st().key, parsed.publicKey)) {
        ESP_LOGW(TAG_CERT, "Certificate isn't for this device's key");
        return CRT_INVALID;
    }
    if (!caDer.empty()) {
        DashCertParsed ca;
        if (!dashCertParse(caDer, ca)) {
            ESP_LOGW(TAG_CERT, "CA doesn't parse");
            return CRT_INVALID;
        }
    }

    Stored next = st();
    if (!caDer.empty()) { // Kept only if it isn't the built-in one
        bool builtIn = (caDer.size() == DASHIO_SERVER_CA_DER_LEN) && (memcmp(caDer.data(), DASHIO_SERVER_CA_DER, DASHIO_SERVER_CA_DER_LEN) == 0);
        next.ca = builtIn ? std::vector<uint8_t>() : caDer;
    }
    bool renewal = (st().state == CertState::CERT) && !st().crt.empty() && (crtDer != st().crt);
    if (renewal) {
        if (next.prevCrt.empty()) { // Keep the certificate that has worked, not an earlier untried renewal
            next.prevCrt = st().crt;
            next.prevKey = st().key;
        }
    } else if (crtDer != st().crt) {
        next.prevCrt.clear();
        wipe(next.prevKey);
    }
    if (forNewKey) {
        wipe(next.key);
        next.key = next.newKey;
        wipe(next.newKey);
    }
    next.crt = crtDer;
    if (next.state == CertState::PASSWORD) {
        next.state = CertState::PENDING;
    }
    next.lastError = 0;
    if (!commit(next)) {
        return CRT_STORE_ERR;
    }
    ESP_LOGI(TAG_CERT, "Certificate %s installed%s, until %lld, state %s", crtSerial().c_str(), renewal ? " (renewal)" : "", (long long)crtNotAfter, stateName(st().state));
    return OK;
}

DashCert::Error DashCert::setState(CertState state) {
    DashCertLockGuard guard;
    if ((state != CertState::PASSWORD) && st().crt.empty()) {
        return CRT_INVALID;
    }
    if (state == st().state) {
        return OK;
    }
    Stored next = st();
    next.state = state;
    if (!commit(next)) {
        return CRT_STORE_ERR;
    }
    ESP_LOGI(TAG_CERT, "Certificate state %s", stateName(state));
    return OK;
}

void DashCert::setLastError(uint16_t code) {
    DashCertLockGuard guard;
    if (st().lastError != code) {
        Stored next = st();
        next.lastError = code;
        commit(next);
    }
}

bool DashCert::confirm() {
    DashCertLockGuard guard;
    if (st().prevCrt.empty()) {
        return false;
    }
    Stored next = st();
    next.prevCrt.clear();
    wipe(next.prevKey);
    if (!commit(next)) {
        return false; // Tried again at the next login
    }
    ESP_LOGI(TAG_CERT, "Renewed certificate %s works", crtSerial().c_str());
    return true;
}

DashCert::Error DashCert::rollback() {
    DashCertLockGuard guard;
    if (st().prevCrt.empty()) {
        return CRT_INVALID;
    }
    Stored next = st();
    wipe(next.key);
    next.key = next.prevKey;
    next.crt = next.prevCrt;
    wipe(next.prevKey);
    next.prevCrt.clear();
    if (!commit(next)) {
        return CRT_STORE_ERR;
    }
    ESP_LOGW(TAG_CERT, "Renewed certificate refused: back to %s", crtSerial().c_str());
    return OK;
}

bool DashCert::renewalUntried() {
    DashCertLockGuard guard;
    return !st().prevCrt.empty();
}

bool DashCert::isInstalled(const std::vector<uint8_t> &crtDer) {
    DashCertLockGuard guard;
    return !st().crt.empty() && (crtDer == st().crt);
}

bool DashCert::renewalDue(int64_t now, int64_t windowS) {
    DashCertLockGuard guard;
    return (st().state == CertState::CERT) && !st().crt.empty() && st().prevCrt.empty() && (now >= crtNotAfter - windowS);
}

DashCert::Error DashCert::reset() {
    DashCertLockGuard guard;
    Stored next;
    if (!commit(next)) {
        return CRT_STORE_ERR;
    }
    ESP_LOGI(TAG_CERT, "Certificate and keys deleted: state PASSWORD");
    return OK;
}

bool DashCert::getLogin(CertLogin &login) {
    DashCertLockGuard guard;
    if ((st().state == CertState::PASSWORD) || st().crt.empty()) {
        return false;
    }
    login.crt = st().crt;
    eraseKey(login.key);
    login.key = st().key;
    if (st().ca.empty()) {
        login.ca.assign(DASHIO_SERVER_CA_DER, DASHIO_SERVER_CA_DER + DASHIO_SERVER_CA_DER_LEN);
    } else {
        login.ca = st().ca;
    }
    login.generation = gen;
    login.clientID = commonName();
    return true;
}

uint32_t DashCert::generation() {
    DashCertLockGuard guard;
    return gen;
}

std::string DashCert::toPEM(const char *label, const std::vector<uint8_t> &der) {
    std::string b64 = base64Encode(der);
    std::string pem = std::string("-----BEGIN ") + label + "-----\n";
    for (size_t at = 0; at < b64.length(); at += 64) {
        pem += b64.substr(at, 64);
        pem += '\n';
    }
    pem += std::string("-----END ") + label + "-----\n";
    if (strstr(label, "PRIVATE") != nullptr) {
        dashCertZero(&b64[0], b64.size());
    }
    return pem;
}

std::string DashCert::base64Encode(const std::vector<uint8_t> &data) {
    return dashCertBase64Encode(data);
}

bool DashCert::base64Decode(const std::string &text, std::vector<uint8_t> &data) {
    return dashCertBase64Decode(text, data);
}

void DashCert::eraseKey(std::vector<uint8_t> &key) {
    wipe(key);
}

// Days since 1970-01-01 of a date in the proleptic Gregorian calendar (Howard Hinnant's days_from_civil)
int64_t DashCert::toEpoch(int year, int mon, int day, int hour, int min, int sec) {
    int64_t y = year - ((mon <= 2) ? 1 : 0);
    int64_t era = ((y >= 0) ? y : (y - 399)) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (mon + ((mon > 2) ? -3 : 9)) + 2) / 5 + day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + hour * 3600 + min * 60 + sec;
}

#endif // ARDUINO_ARCH_ESP8266
