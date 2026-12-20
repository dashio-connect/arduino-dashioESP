/*
 * Ported from esp-idf-dashio: cert/dashio_cert.cpp @ 7e90e6d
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
 */

#include "dashio_cert.hpp"
#include "dashio_server_ca.h"

#include <cstdio>
#include <cstring>
#include <mutex>

#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/oid.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/x509_csr.h"

CertStore *dashCertDefaultStore(); // cert_store_nvs.cpp, or the host tests'

namespace {

    const char *TAG_CERT = "DashCert";

    const uint8_t BLOB_VERSION = 1;
    const size_t MAX_DER_LEN = 2048; // A certificate or CA: a P-256 one is about 500 bytes, an RSA 2048 one about 1000
    const size_t KEY_DER_BUF_LEN = 200; // A P-256 key, SEC1 DER, is about 121 bytes
    const size_t CSR_DER_BUF_LEN = 512; // A P-256 request is about 300 bytes

    struct Stored {
        CertState state = CertState::PASSWORD;
        uint16_t lastError = 0;
        std::vector<uint8_t> key;     // The certificate's key, SEC1 DER
        std::vector<uint8_t> newKey;  // A key made for a request, not yet certified
        std::vector<uint8_t> prevKey; // A renewal's predecessor's key, until the renewal has worked
        std::vector<uint8_t> crt;     // The certificate, DER
        std::vector<uint8_t> prevCrt; // A renewal's predecessor, until the renewal has worked
        std::vector<uint8_t> ca;      // An installed Server CA, DER; empty for the built-in one
    };

    // Made on first use rather than at start-up: a global with a constructor stays in every application that
    // links this file, even one that never calls it.
    std::mutex &certMutex() {
        static std::mutex value;
        return value;
    }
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

    bool rngReady = false;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;

    void wipe(std::vector<uint8_t> &data) {
        if (!data.empty()) {
            mbedtls_platform_zeroize(data.data(), data.size());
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

    // A parsed certificate, freed when it goes out of scope
    struct ParsedCrt {
        mbedtls_x509_crt crt;
        ParsedCrt() { mbedtls_x509_crt_init(&crt); }
        ~ParsedCrt() { mbedtls_x509_crt_free(&crt); }
        bool parse(const std::vector<uint8_t> &der) {
            return !der.empty() && (mbedtls_x509_crt_parse_der(&crt, der.data(), der.size()) == 0);
        }
    };

    // A private key, freed when it goes out of scope
    struct ParsedKey {
        mbedtls_pk_context pk;
        ParsedKey() { mbedtls_pk_init(&pk); }
        ~ParsedKey() { mbedtls_pk_free(&pk); }
        bool parse(const std::vector<uint8_t> &der) {
            return !der.empty() && (mbedtls_pk_parse_key(&pk, der.data(), der.size(), nullptr, 0, mbedtls_ctr_drbg_random, &drbg) == 0);
        }
    };

    bool publicKeyDer(const mbedtls_pk_context *pk, std::vector<uint8_t> &out) {
        uint8_t buf[KEY_DER_BUF_LEN];
        int len = mbedtls_pk_write_pubkey_der(pk, buf, sizeof(buf)); // At the end of the buffer
        if (len <= 0) {
            return false;
        }
        out.assign(buf + sizeof(buf) - len, buf + sizeof(buf));
        return true;
    }

    // Whether a private key, DER, is the one a certificate carries
    bool keyMatches(const std::vector<uint8_t> &keyDer, const std::vector<uint8_t> &crtPublic) {
        ParsedKey key;
        std::vector<uint8_t> keyPublic;
        return key.parse(keyDer) && publicKeyDer(&key.pk, keyPublic) && (keyPublic == crtPublic);
    }

    bool namesThisDevice(const mbedtls_x509_crt &crt) {
        for (const mbedtls_x509_name *name = &crt.subject; name != nullptr; name = name->next) {
            if (MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid) == 0) {
                return (name->val.len == commonName().length()) && (memcmp(name->val.p, commonName().data(), name->val.len) == 0);
            }
        }
        return false;
    }

    // The serial number in lowercase hex, without leading zeros, as the server writes it
    std::string formatSerial(const mbedtls_x509_buf &serial) {
        const uint8_t *p = serial.p;
        size_t n = serial.len;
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
        ParsedCrt parsed;
        if (parsed.parse(st().crt)) {
            crtSerial() = formatSerial(parsed.crt.serial);
            const mbedtls_x509_time &t = parsed.crt.valid_to;
            crtNotAfter = DashCert::toEpoch(t.year, t.mon, t.day, t.hour, t.min, t.sec);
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

    bool rngInit() {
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

    bool generateKey(std::vector<uint8_t> &der) {
        ParsedKey key;
        int ret = mbedtls_pk_setup(&key.pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
        if (ret == 0) {
            ret = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key.pk), mbedtls_ctr_drbg_random, &drbg);
        }
        uint8_t buf[KEY_DER_BUF_LEN];
        int len = (ret == 0) ? mbedtls_pk_write_key_der(&key.pk, buf, sizeof(buf)) : ret; // At the end of the buffer
        if (len <= 0) {
            ESP_LOGE(TAG_CERT, "Can't make a key pair: -0x%04x", (unsigned int)-len);
            return false;
        }
        wipe(der);
        der.assign(buf + sizeof(buf) - len, buf + sizeof(buf));
        mbedtls_platform_zeroize(buf, sizeof(buf));
        return true;
    }

    // The subject for the request, CN=d-<device ID>, with the characters mbedtls_x509_string_to_names
    // treats as special escaped
    std::string subjectName() {
        std::string subject = "CN=";
        for (char c : commonName()) {
            if (strchr(",=+<>#;\"\\", c) != nullptr) {
                subject += '\\';
            }
            subject += c;
        }
        return subject;
    }

    bool writeRequest(const std::vector<uint8_t> &keyDer, std::vector<uint8_t> &csrDer) {
        ParsedKey key;
        if (!key.parse(keyDer)) {
            ESP_LOGE(TAG_CERT, "Can't load the key for the request");
            return false;
        }
        mbedtls_x509write_csr csr;
        mbedtls_x509write_csr_init(&csr);
        mbedtls_x509write_csr_set_md_alg(&csr, MBEDTLS_MD_SHA256);
        mbedtls_x509write_csr_set_key(&csr, &key.pk);
        int ret = mbedtls_x509write_csr_set_subject_name(&csr, subjectName().c_str());
        uint8_t buf[CSR_DER_BUF_LEN];
        if (ret == 0) {
            ret = mbedtls_x509write_csr_der(&csr, buf, sizeof(buf), mbedtls_ctr_drbg_random, &drbg); // At the end of the buffer
        }
        mbedtls_x509write_csr_free(&csr);
        if (ret <= 0) {
            ESP_LOGE(TAG_CERT, "Can't make the request: -0x%04x", (unsigned int)-ret);
            return false;
        }
        csrDer.assign(buf + sizeof(buf) - ret, buf + sizeof(buf));
        return true;
    }

} // namespace

DashCert::Error DashCert::init(const std::string &deviceID, CertStore *certStore) {
    std::lock_guard<std::mutex> guard(certMutex());
    if (!rngInit()) {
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
        ParsedCrt parsed;
        std::vector<uint8_t> crtPublic;
        if (!parsed.parse(st().crt) || !namesThisDevice(parsed.crt) || !publicKeyDer(&parsed.crt.pk, crtPublic) || !keyMatches(st().key, crtPublic)) {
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
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
    if (!rngReady) {
        return CRT_NOT_SUPPORTED;
    }
    Stored next = st();
    bool keyMade = false;
    if (newKey || (st().key.empty() && st().newKey.empty())) {
        if (!generateKey(next.newKey)) {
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
    std::lock_guard<std::mutex> guard(certMutex());
    if ((crtDer.size() > MAX_DER_LEN) || (caDer.size() > MAX_DER_LEN)) {
        ESP_LOGW(TAG_CERT, "Certificate or CA too long");
        return CRT_INVALID;
    }
    ParsedCrt parsed;
    if (!parsed.parse(crtDer)) {
        ESP_LOGW(TAG_CERT, "Certificate doesn't parse");
        return CRT_INVALID;
    }
    if (!namesThisDevice(parsed.crt)) {
        ESP_LOGW(TAG_CERT, "Certificate isn't for %s", commonName().c_str());
        return CRT_INVALID;
    }
    std::vector<uint8_t> crtPublic;
    if (!publicKeyDer(&parsed.crt.pk, crtPublic)) {
        return CRT_INVALID;
    }
    bool forNewKey = keyMatches(st().newKey, crtPublic);
    if (!forNewKey && !keyMatches(st().key, crtPublic)) {
        ESP_LOGW(TAG_CERT, "Certificate isn't for this device's key");
        return CRT_INVALID;
    }
    if (!caDer.empty()) {
        ParsedCrt ca;
        if (!ca.parse(caDer)) {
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
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
    if (st().lastError != code) {
        Stored next = st();
        next.lastError = code;
        commit(next);
    }
}

bool DashCert::confirm() {
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
    return !st().prevCrt.empty();
}

bool DashCert::isInstalled(const std::vector<uint8_t> &crtDer) {
    std::lock_guard<std::mutex> guard(certMutex());
    return !st().crt.empty() && (crtDer == st().crt);
}

bool DashCert::renewalDue(int64_t now, int64_t windowS) {
    std::lock_guard<std::mutex> guard(certMutex());
    return (st().state == CertState::CERT) && !st().crt.empty() && st().prevCrt.empty() && (now >= crtNotAfter - windowS);
}

DashCert::Error DashCert::reset() {
    std::lock_guard<std::mutex> guard(certMutex());
    Stored next;
    if (!commit(next)) {
        return CRT_STORE_ERR;
    }
    ESP_LOGI(TAG_CERT, "Certificate and keys deleted: state PASSWORD");
    return OK;
}

bool DashCert::getLogin(CertLogin &login) {
    std::lock_guard<std::mutex> guard(certMutex());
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
    std::lock_guard<std::mutex> guard(certMutex());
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
        mbedtls_platform_zeroize(&b64[0], b64.size());
    }
    return pem;
}

std::string DashCert::base64Encode(const std::vector<uint8_t> &data) {
    size_t len = 0;
    mbedtls_base64_encode(nullptr, 0, &len, data.data(), data.size()); // The length, with a terminator
    std::string out(len, '\0');
    if ((len == 0) || (mbedtls_base64_encode(reinterpret_cast<unsigned char *>(&out[0]), len, &len, data.data(), data.size()) != 0)) {
        return "";
    }
    out.resize(len);
    return out;
}

bool DashCert::base64Decode(const std::string &text, std::vector<uint8_t> &data) {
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
