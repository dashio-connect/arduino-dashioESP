/*
 DashioCertESP.cpp - device certificate login (L1) for DashioMQTT on the ESP32. New in 1.6.0.
 Only linked into a sketch that calls DashioMQTT::enableCertificates().

 The device logs in to the Dash server with its owner's password, asks the server to sign a request for a key it makes
 (SVR_CSR), installs the certificate it gets back (SVR_CRT) and logs in again on port 8885 with it. Once that has
 worked (CERT) the Dash password is erased and the server told (SVR_STATUS). In its last year the certificate is
 renewed for a new key, and a renewed certificate the server refuses is rolled back. The protocol is dash_docs
 ClientCertificates/DashIO_Client_Certificates.md; this follows esp-idf-dashio's dashioCertSession.cpp, with the store
 (cert/dashio_cert.cpp, ported unchanged) kept sealed under the device's key (dashio_device_key_esp.h) in NVS.

 Threads: connecting(), connected() and tick() run on the task that owns the MQTT client (the MQTT task, or loop()
 with esp32_mqtt_blocking), so the session's state is that task's own. Messages reach dataMessage() on loop() and
 are handed over in the inbox; the data field of SVR_CRT is collected by certField() on the task that parses it.

 MIT License

 Copyright (c) 2026 Craig Tuffnell, DashIO Connect Limited

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in all
 copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
*/

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32H2)

#include "DashioESP.h"
#include "DashioProvisionESP.h"
#include "DashioControls.h"
#include "dashio_device_key_esp.h"
#include "cert/dashio_cert.hpp"
#include "esp_timer.h"
#include "mbedtls/platform_util.h"
#include <algorithm>
#include <mutex>
#include <string>
#include <time.h>

// The store, sealed in NVS: cert/dashio_cert.cpp asks for it
CertStore *dashCertDefaultStore();

// What enableCertificates() needs of DashioMQTT's private members (a friend of it)
struct DashCertAccess {
    static void connecting(DashioMQTT *mqtt, const char *&clientID, const char *&user, const char *&pass);
    static void connected(DashioMQTT *mqtt, bool ok);
    static void tick(DashioMQTT *mqtt);
    static void reopen(DashioMQTT *mqtt);
    static bool loggedIn(DashioMQTT *mqtt);
    static void status(DashioMQTT *mqtt, StatusCode code); // The sketch's status callback, from run() on loop()
};

namespace {

const char CERT_NAMESPACE[] = "dashcert";
const char CERT_BLOB[] = "cert";
const uint16_t CERT_PORT = 8885;
const int CERT_INCOMING_BUFFER = 1536; // The spec's least for a CRT message with a P-256 certificate and the CA
const size_t MAX_DATA_FIELD = 4096;    // A certificate in base64 (about 650 characters for P-256)
const time_t MIN_VALID_TIME = 1700000000; // A clock earlier than this (2023-11-14) hasn't been set

const int64_t REQUEST_TIMEOUT_S = 60;       // No reply to SVR_CSR: ask again
const int64_t REQUEST_MAX_WAIT_S = 3600;    // The wait doubles after each unanswered request, up to this
const int64_t RATE_LIMIT_RETRY_S = 60;      // ERR 412: the server answers one request a minute
const int64_t PENDING_RETRY_S = 3600;       // PENDING: after a refusal, the password for at least this long
const int64_t RENEW_INTERVAL_S = 24 * 3600; // At most one renewal request a day
const int64_t DAY_S = 24 * 3600;
const int64_t RENEW_WINDOW_S = 365 * DAY_S; // Renewal in the certificate's last year
const int CERT_FIRST_WAIT_S = 10;           // CERT: the wait after the first refused certificate login, doubling
const int CERT_FAIL_ADVICE = 3;             // Certificate logins failed in a row in CERT before the advice is printed

const char CRT_ID[] = "CRT";
const char DATA_NOT_SUPPORTED[] = "20"; // The Data Updater's ERR for a step the firmware can't do

// ---- The store ----

class SealedCertStore : public CertStore {
public:
    bool load(std::vector<uint8_t> &blob) override {
        Preferences prefs;
        if (!prefs.begin(CERT_NAMESPACE, true)) {
            return false; // Nothing saved yet
        }
        size_t stored = prefs.getBytesLength(CERT_BLOB);
        size_t len = 0;
        bool ok = (stored > DASH_SEALED_HEADER_LEN);
        if (ok) {
            blob.resize(stored - DASH_SEALED_HEADER_LEN);
            ok = dashSealedLoad(prefs, CERT_BLOB, blob.data(), blob.size(), len);
        }
        prefs.end();
        if (!ok) {
            mbedtls_platform_zeroize(blob.data(), blob.size());
            blob.clear();
            return false;
        }
        blob.resize(len);
        return true;
    }

    bool save(const std::vector<uint8_t> &blob) override {
        Preferences prefs;
        if (!prefs.begin(CERT_NAMESPACE, false)) {
            return false;
        }
        bool ok = dashSealedSave(prefs, CERT_BLOB, blob.data(), blob.size());
        prefs.end();
        return ok;
    }
};

// ---- Shared with loop() and the parsing tasks, under lock() ----

std::mutex &lock() {
    static std::mutex value; // On first use: a global with a constructor would be linked into every sketch
    return value;
}

struct Inbox {
    bool certificate = false; // SVR_CRT
    std::string json;
    std::string data;
    bool error = false;       // ERR from the server
    int code = 0;
    bool newLogin = false;    // A new Dash login from the app
};
Inbox *inbox = nullptr;

// certField(): the data field of the SVR_CRT being parsed, then the last whole one
std::string *field = nullptr;
std::string *fieldDone = nullptr;
bool fieldAccepting = false;

// ---- Set by enableCertificates() ----

DashioMQTT *mqtt = nullptr;
DashioProvision *provision = nullptr;
const DashDataOps *dashDataNext = nullptr;
void (*dataFieldNext)(MessageData *message, int chr) = nullptr;
bool initialised = false; // DashCert::init(), once the device ID is known
volatile bool erasePassword = false; // The first certificate login: dataMessage() erases the provisioned password

// ---- The task that owns the MQTT client's own ----

struct Session {
    std::string clientID;      // d-<deviceID>
    std::string caPem;         // The TLS client keeps pointers to these while it connects
    std::string crtPem;
    std::string keyPem;
    bool certSession = false;  // This connection chose the certificate
    bool loginPending = false; // A login to handle once subscribed
    int64_t pendingRetryS = 0; // PENDING: no certificate login before this (uptime s), after a refusal
    bool pendingRetryAsked = false;
    std::string request;       // The SVR_CSR being asked, sent again until the server replies
    bool requestIsRenewal = false;
    int64_t deadlineS = 0;
    int64_t waitS = REQUEST_TIMEOUT_S;
    int64_t renewAskedS = 0;   // Uptime of the last renewal the server answered, 0 for none
    int certFailRun = 0;
};
Session *session = nullptr;

int64_t nowS() {
    return esp_timer_get_time() / 1000000;
}

void wipe(std::string &secret) {
    if (!secret.empty()) {
        mbedtls_platform_zeroize(&secret[0], secret.size());
    }
    secret.clear();
}

void initStore() {
    std::lock_guard<std::mutex> guard(lock());
    if (!initialised && (mqtt != nullptr)) {
        initialised = true;
        DashCert::init(mqtt->dashioDevice->deviceID.c_str());
    }
}

std::string crtMessage(const char *type, const std::string &json, const std::string &data = "") {
    std::string message = std::string("\t") + mqtt->dashioDevice->deviceID.c_str() + "\tDATA\t" + CRT_ID + "\t" + type + "\t" + json;
    if (!data.empty()) {
        message += "\t" + data;
    }
    return message + "\n";
}

// A string value in a JSON object, e.g. "caCert":"MIIB...". Enough for the CRT messages: no escapes in the values
bool jsonString(const String &json, const char *key, std::string &value) {
    String pattern = String("\"") + key + "\"";
    int at = json.indexOf(pattern);
    if (at < 0) {
        return false;
    }
    at += pattern.length();
    while ((at < (int)json.length()) && ((json[at] == ' ') || (json[at] == ':'))) {
        at++;
    }
    if ((at >= (int)json.length()) || (json[at] != '"')) {
        return false;
    }
    int end = json.indexOf('"', at + 1);
    if (end < 0) {
        return false;
    }
    value = json.substring(at + 1, end).c_str();
    return true;
}

// The REQUEST INFO reply's and SVR_STATUS's JSON
std::string infoJSON(bool forRequest) {
    CertInfo info = DashCert::getInfo();
    std::string json = "{";
    if (forRequest) {
        json += "\"action\":\"INFO\",";
    }
    json += std::string("\"state\":\"") + DashCert::stateName(info.state) + "\",\"keyTypes\":[\"" + DashCert::KEY_TYPE + "\"]";
    if (info.hasKey) {
        json += std::string(",\"keyType\":\"") + DashCert::KEY_TYPE + "\"";
    }
    uint16_t lastError = info.lastError;
    if (info.hasCert) {
        json += ",\"serial\":\"" + info.serial + "\",\"notAfter\":" + std::to_string((long long)info.notAfter);
        time_t now = time(nullptr);
        if ((lastError == 0) && (now >= MIN_VALID_TIME) && ((int64_t)now > info.notAfter)) {
            lastError = DashCert::CRT_EXPIRED;
        }
    }
    return json + ",\"lastError\":" + std::to_string(lastError) + "}";
}

// ---- The session, on the task that owns the MQTT client ----

void stopRequest() {
    session->request.clear();
    session->deadlineS = 0;
}

void ask() {
    if (!DashCertAccess::loggedIn(mqtt)) {
        stopRequest(); // Started again on the next connection
        return;
    }
    Serial.println(F("Certificate: asking the Dash server for one"));
    mqtt->sendMessage(session->request.c_str(), announce_topic);
    session->deadlineS = nowS() + session->waitS;
}

void startRequest(bool renew) {
    std::vector<uint8_t> csr;
    DashCert::Error err = DashCert::makeRequest(renew, csr); // A renewal is for a new key. About 0.3 s
    if (err != DashCert::OK) {
        Serial.printf("Certificate: can't make the request (%d)\n", (int)err);
        DashCert::setLastError(err);
        return;
    }
    std::string options = std::string("{\"keyType\":\"") + DashCert::KEY_TYPE + "\",\"renew\":" + (renew ? "true" : "false") + ",\"needCA\":false}";
    session->request = crtMessage("SVR_CSR", options, DashCert::base64Encode(csr));
    session->requestIsRenewal = renew;
    session->waitS = REQUEST_TIMEOUT_S;
    ask();
}

void sendStatus() {
    if (DashCertAccess::loggedIn(mqtt)) {
        mqtt->sendMessage(crtMessage("SVR_STATUS", infoJSON(false)).c_str(), announce_topic);
    }
}

// The first login with the certificate: no going back to the password
void enterCert() {
    if (DashCert::setState(CertState::CERT) != DashCert::OK) {
        Serial.println(F("Certificate: can't save the CERT state"));
        return;
    }
    DashCert::setLastError(0);
    erasePassword = (provision != nullptr); // On loop(), where provisioning saves
    Serial.println(F("Certificate login works: the Dash password is erased"));
}

// Logged in with the certificate in CERT: renew it in its last year, by the clock (set from the server's CLK just
// after the login), at most once a day
void checkRenewal() {
    time_t now = time(nullptr);
    if (!session->certSession || !session->request.empty() || (DashCert::state() != CertState::CERT) ||
        (now < MIN_VALID_TIME) || !DashCertAccess::loggedIn(mqtt)) {
        return;
    }
    CertInfo info = DashCert::getInfo();
    if (info.hasCert && ((int64_t)now > info.notAfter) && (info.lastError != DashCert::CRT_EXPIRED)) {
        DashCert::setLastError(DashCert::CRT_EXPIRED); // The server will refuse it soon
    }
    if (!DashCert::renewalDue(now, RENEW_WINDOW_S) ||
        ((session->renewAskedS != 0) && ((nowS() - session->renewAskedS) < RENEW_INTERVAL_S))) {
        return;
    }
    Serial.printf("Certificate expires in %lld days: renewing\n", (long long)((info.notAfter - (int64_t)now) / DAY_S));
    startRequest(true);
}

void onLoggedIn(bool certificateLogin) {
    stopRequest();
    session->pendingRetryAsked = false;
    CertState state = DashCert::state();
    if (certificateLogin) {
        session->certFailRun = 0;
        if (state == CertState::PENDING) {
            enterCert();
            sendStatus();
        } else if (DashCert::confirm()) { // A renewed certificate has worked
            DashCert::setLastError(0);
            sendStatus();
        } else if (DashCert::getInfo().lastError != 0) { // It works again
            DashCert::setLastError(0);
            sendStatus();
        }
        checkRenewal();
    } else if (state == CertState::PENDING) {
        sendStatus(); // Fell back to the password, with lastError
    } else if (state == CertState::PASSWORD) {
        startRequest(false);
    }
}

void onLoginFailed() {
    CertState state = DashCert::state();
    DashCert::setLastError(DashCert::CRT_HANDSHAKE_REFUSED);
    if (state == CertState::PENDING) {
        session->pendingRetryS = nowS() + PENDING_RETRY_S; // From the next connect
        Serial.println(F("Certificate: the new certificate didn't log in, using the Dash password for an hour"));
    } else if ((state == CertState::CERT) && DashCert::renewalUntried()) {
        DashCert::rollback(); // The next connect uses the certificate that has worked
        Serial.println(F("Certificate: the renewed certificate didn't log in, back to the previous one"));
    } else if ((state == CertState::CERT) && (++session->certFailRun == CERT_FAIL_ADVICE)) {
        // A network failure looks the same, so don't say which
        Serial.print(F("Certificate: can't log in with it ("));
        Serial.print(CERT_FAIL_ADVICE);
        Serial.println(F(" tries). If the network is fine, the Dash server may have revoked it: send the Dash login from the app again for a new one"));
    }
}

// The server has answered a renewal request: only then does it count for the once a day, so a request lost with the
// connection is asked again on the next one
void renewAnswered() {
    if (session->requestIsRenewal) {
        session->renewAskedS = nowS();
    }
}

void onServerCertificate(const std::string &json, const std::string &data) {
    // Installed even when its request was dropped with a connection: install() only takes a certificate for one of
    // the device's keys, naming the device
    renewAnswered();
    stopRequest();
    std::vector<uint8_t> crt;
    std::vector<uint8_t> ca;
    bool decoded = DashCert::base64Decode(data, crt);
    std::string caText;
    if (jsonString(String(json.c_str()), "caCert", caText) && !caText.empty()) {
        decoded = decoded && DashCert::base64Decode(caText, ca);
    }
    if (decoded && DashCert::isInstalled(crt)) { // A second answer to the same request
        return;
    }
    DashCert::Error err = decoded ? DashCert::install(crt, ca) : DashCert::CRT_INVALID;
    if (err != DashCert::OK) {
        Serial.printf("Certificate: the Dash server's certificate wasn't installed (%d)\n", (int)err);
        DashCert::setLastError(err);
        return;
    }
    session->pendingRetryS = 0; // A new certificate: try it now, not after an earlier one's hour
    Serial.println(F("Certificate installed: logging in again with it"));
    DashCertAccess::status(mqtt, certificateInstalled);
    DashCertAccess::reopen(mqtt);
}

void onServerError(int code) {
    if (session->request.empty()) {
        return; // Not asked on this connection
    }
    Serial.printf("Certificate: the Dash server didn't sign the request (%d)\n", code);
    DashCertAccess::status(mqtt, certificateRefused);
    renewAnswered();
    if (DashCert::state() == CertState::PASSWORD) { // A first certificate refused. A renewal's 411 or 412 isn't an error
        DashCert::setLastError(code);
    }
    if (code == DashCert::CRT_RATE_LIMIT) {
        session->deadlineS = nowS() + RATE_LIMIT_RETRY_S;
    } else if (code != DashCert::CRT_SERVER_ERR) { // 413 keeps to the backoff
        stopRequest(); // 410 until the next connection; 411 (a renewal too early) until then too
    }
}

// A new Dash login from the app: back to PASSWORD, keys and certificates deleted, and a new key for the next one
void onNewLogin() {
    session->pendingRetryS = 0;
    stopRequest();
    if (DashCert::getInfo().hasKey || (DashCert::state() != CertState::PASSWORD)) {
        DashCert::reset();
    }
    if (session->certSession) {
        DashCertAccess::reopen(mqtt); // With the new password
    }
}

// ---- Messages, on loop() ----

void reply(MessageData *message, void *connection, const std::string &text) {
    switch (message->connectionType) {
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
    case BLE_CONN:
        static_cast<DashioBLE *>(connection)->sendMessage(text.c_str()); // With session security, only to apps past the key exchange
        break;
#endif
    case TCP_CONN:
        static_cast<DashioTCP *>(connection)->sendMessage(text.c_str(), message->connectionHandle);
        break;
    case MQTT_CONN:
        static_cast<DashioMQTT *>(connection)->sendMessage(text.c_str());
        break;
    default:
        break;
    }
}

bool certMessage(MessageData *message, void *connection) {
    if ((message->control != dataTransfer) || (message->idStr != CRT_ID)) {
        return false;
    }
    initStore();
    const String &type = message->payloadStr;
    bool fromServer = (message->connectionType == MQTT_CONN);
    if (fromServer && (type == "SVR_CRT")) {
        std::lock_guard<std::mutex> guard(lock());
        inbox->certificate = true;
        inbox->json = message->payloadStr2.c_str();
        inbox->data.swap(*fieldDone);
        fieldDone->clear();
    } else if (fromServer && (type == "ERR")) {
        std::lock_guard<std::mutex> guard(lock());
        inbox->error = true;
        inbox->code = message->payloadStr2.toInt();
    } else if (type == "REQUEST") {
        std::string action;
        if (jsonString(message->payloadStr2, "action", action) && (action == "INFO")) {
            reply(message, connection, crtMessage("REQUEST", infoJSON(true)));
        } else {
            Serial.println(F("Certificate: REQUEST CSR from the app isn't supported yet: ERR 20"));
            reply(message, connection, crtMessage("ERR", DATA_NOT_SUPPORTED));
        }
    } else if (type == "UPDATE") {
        Serial.println(F("Certificate: UPDATE from the app isn't supported yet: ERR 20"));
        reply(message, connection, crtMessage("ERR", DATA_NOT_SUPPORTED));
    }
    return true; // Any other CRT message is ignored
}

// Every received message, and nullptr from each connection's run(): DashDataOps::message
bool dataMessage(MessageData *message, void *connection) {
    if (message == nullptr) {
        if (erasePassword && (provision != nullptr)) {
            erasePassword = false;
            mbedtls_platform_zeroize(provision->dashPassword, sizeof(provision->dashPassword));
            provision->save();
        }
    } else if (certMessage(message, connection)) {
        return true;
    }
    return (dashDataNext != nullptr) && dashDataNext->message(message, connection);
}

void dataProved(ConnectionType type) {
    if (dashDataNext != nullptr) {
        dashDataNext->proved(type);
    }
}

void dataMqttBegin(DashioMQTT *_mqtt) {
    if ((dashDataNext != nullptr) && (dashDataNext->mqttBegin != nullptr)) {
        dashDataNext->mqttBegin(_mqtt);
    }
}

// MessageData::dataFieldHook: SVR_CRT's certificate, from the server only
void certField(MessageData *message, int chr) {
    if (chr == DASH_DATA_FIELD_START) {
        std::lock_guard<std::mutex> guard(lock());
        fieldAccepting = (message->connectionType == MQTT_CONN) && (message->idStr == CRT_ID) && (message->payloadStr == "SVR_CRT");
        field->clear();
    } else if (fieldAccepting) {
        std::lock_guard<std::mutex> guard(lock());
        if (chr == DASH_DATA_FIELD_END) {
            fieldAccepting = false;
            fieldDone->swap(*field);
            field->clear();
        } else if (field->length() < MAX_DATA_FIELD) {
            field->push_back((char)chr);
        }
    }
    if (dataFieldNext != nullptr) {
        dataFieldNext(message, chr);
    }
}

void onDashLogin() {
    if (inbox == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(lock());
    inbox->newLogin = true;
}

} // namespace

CertStore *dashCertDefaultStore() {
    static SealedCertStore store;
    return &store;
}

// ---- DashioMQTT's side ----

void DashCertAccess::status(DashioMQTT *_mqtt, StatusCode code) {
    _mqtt->notifyStatus(code);
}

bool DashCertAccess::loggedIn(DashioMQTT *_mqtt) {
    return _mqtt->state == subscribed;
}

void DashCertAccess::reopen(DashioMQTT *_mqtt) {
    _mqtt->mqttClient.disconnect();
    _mqtt->state = disconnected;
    _mqtt->mqttConnectCount = 0; // checkConnection() connects again at once
}

void DashCertAccess::connecting(DashioMQTT *_mqtt, const char *&clientID, const char *&user, const char *&pass) {
    initStore();
    CertState state = DashCert::state();
    bool useCert = (state == CertState::CERT) || ((state == CertState::PENDING) && (nowS() >= session->pendingRetryS));
    CertLogin login;
    if (useCert && DashCert::getLogin(login)) {
        session->caPem = DashCert::toPEM("CERTIFICATE", login.ca);
        session->crtPem = DashCert::toPEM("CERTIFICATE", login.crt);
        wipe(session->keyPem);
        session->keyPem = DashCert::toPEM("EC PRIVATE KEY", login.key);
        DashCert::eraseKey(login.key);
        session->clientID = login.clientID;
        _mqtt->wifiClient.setCACert(session->caPem.c_str());
        _mqtt->wifiClient.setCertificate(session->crtPem.c_str());
        _mqtt->wifiClient.setPrivateKey(session->keyPem.c_str());
        _mqtt->mqttClient.setHost(_mqtt->mqttHost, CERT_PORT);
        clientID = session->clientID.c_str();
        user = nullptr; // Ignored on 8885
        pass = nullptr;
        Serial.print(F("(certificate) "));
    } else {
        useCert = false;
        _mqtt->wifiClient.setCertificate(nullptr);
        _mqtt->wifiClient.setPrivateKey(nullptr);
        _mqtt->enableCertCheck(); // ISRG Root X1 for 8883
        _mqtt->mqttClient.setHost(_mqtt->mqttHost, _mqtt->mqttPort);
    }
    session->certSession = useCert;
}

void DashCertAccess::connected(DashioMQTT *_mqtt, bool ok) {
    if (session->certSession) { // The TLS client has its own copy of the key now
        _mqtt->wifiClient.setPrivateKey(nullptr);
        wipe(session->keyPem);
    }
    if (ok) {
        session->loginPending = true; // Handled in tick() once subscribed, so the server's replies reach the device
    } else if (session->certSession) {
        status(_mqtt, mqttLoginRefused); // A refused handshake looks the same as a network failure, as in zephyr-dashio
        onLoginFailed();
        if ((DashCert::state() == CertState::CERT) && (session->certFailRun > 0)) {
            // Refused in CERT (revoked or expired, or no network): a wait that doubles up to an hour. checkConnection()
            // connects when the count reaches 0, counting up once a second
            int64_t waitS = std::min<int64_t>((int64_t)CERT_FIRST_WAIT_S << std::min(session->certFailRun - 1, 9), REQUEST_MAX_WAIT_S);
            _mqtt->mqttConnectCount = -(int)waitS;
        }
    }
}

void DashCertAccess::tick(DashioMQTT *_mqtt) {
    if (session == nullptr) {
        return;
    }
    Inbox in;
    {
        std::lock_guard<std::mutex> guard(lock());
        std::swap(in, *inbox);
    }
    if (in.newLogin) {
        onNewLogin();
    }
    bool connected = loggedIn(_mqtt);
    if (session->loginPending && connected) {
        session->loginPending = false;
        onLoggedIn(session->certSession);
    }
    if (in.certificate) {
        onServerCertificate(in.json, in.data);
    }
    if (in.error) {
        onServerError(in.code);
    }
    if (!session->request.empty() && !connected) {
        stopRequest(); // Asked again on the next connection
    }
    if (!session->request.empty() && (nowS() >= session->deadlineS)) {
        session->waitS = std::min(session->waitS * 2, REQUEST_MAX_WAIT_S);
        ask();
    }
    // PENDING on the password after a refusal: try the certificate again once the hour is up
    if (connected && !session->certSession && !session->pendingRetryAsked && (session->pendingRetryS > 0) &&
        (nowS() >= session->pendingRetryS) && (DashCert::state() == CertState::PENDING)) {
        session->pendingRetryAsked = true;
        Serial.println(F("Certificate: trying it again"));
        reopen(_mqtt);
    }
    checkRenewal(); // Once the server's CLK has set the clock
}

void DashioMQTT::enableCertificates(DashioProvision &_provision) {
    if (session != nullptr) {
        return; // One DashioMQTT
    }
    provision = &_provision;
    enableCertificates();
    if (session == nullptr) {
        provision = nullptr; // Not the Dash server: certificates stay off
        return;
    }
    DashioProvision::dashLoginHook = onDashLogin;
}

void DashioMQTT::enableCertificates() {
    static const DashCertOps ops = {DashCertAccess::connecting, DashCertAccess::connected, DashCertAccess::tick};
    static const DashDataOps dataOps = {dataMessage, dataProved, dataMqttBegin};
    if (session != nullptr) {
        return; // One DashioMQTT
    }
    if (strcmp(mqttHost, DASH_SERVER) != 0) {
        Serial.println(F("DashIO: certificates are only for the Dash server: logging in with the password"));
        return;
    }
    if (provision == nullptr) {
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: the Dash password is in the sketch, so it can't be erased once the certificate works. Use dashProvision for the Dash login (see the guide)");
    }
    mqtt = this;
    session = new Session();
    inbox = new Inbox();
    field = new std::string();
    fieldDone = new std::string();
    enableCertCheck();    // The password login's server is checked too
    enableServerClock();  // For renewal
    if (incomingBufferSize < CERT_INCOMING_BUFFER) {
        incomingBufferSize = CERT_INCOMING_BUFFER;
    }
    MessageData::controlHook = dashLibraryControl; // DATA messages parsed
    dataFieldNext = MessageData::dataFieldHook;
    MessageData::dataFieldHook = certField;
    dashDataNext = dashData;
    dashData = &dataOps;
    certOps = &ops;
}

#endif
