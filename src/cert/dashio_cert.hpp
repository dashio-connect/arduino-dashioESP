/*
 * Ported from esp-idf-dashio: cert/include/dashio_cert.hpp @ d000d56
 * Changes: none (moved beside its .cpp).
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * dashio_cert.hpp
 *
 * The device's own certificate for logging in to the Dash server on port 8885: its ECC P-256 key,
 * the signing request (CSR) it sends to be signed, the certificate it gets back, and its login
 * state (PASSWORD, PENDING, CERT). The spec is dash_docs ClientCertificates/DashIO_Client_Certificates.md;
 * this is a port of zephyr-dashio's src/cert/dashio_cert.c, with the keys in the store rather than PSA.
 *
 * Everything is kept in one blob in encrypted NVS (namespace "dashcert"), so each change is saved
 * in one step: a power cut leaves either the old state or the new one. A factory reset erases the
 * NVS partition, and with it the key and certificate.
 *
 * The functions are thread safe. Making a key takes a moment (about 100 ms on the ESP32-S3): call
 * makeRequest() from a task that can wait, not from a NimBLE or MQTT event handler.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Which login the device uses (the spec's "device's states")
enum class CertState : uint8_t {
    PASSWORD = 0, // No certificate: the password on 8883
    PENDING = 1,  // A certificate not yet used: 8885, falling back to the password if it's refused
    CERT = 2,     // A certificate that has worked: 8885 only, the password erased
};

struct CertInfo {
    CertState state = CertState::PASSWORD;
    bool hasKey = false;  // A key, for the certificate or for a request
    bool hasCert = false; // A certificate (PENDING or CERT)
    std::string serial;   // The certificate's serial number, lowercase hex
    int64_t notAfter = 0; // Its expiry, epoch seconds
    uint16_t lastError = 0; // The last DashCert::Error, 0 for none
};

// What a connection needs to log in with the certificate
struct CertLogin {
    std::vector<uint8_t> crt; // The certificate, DER
    std::vector<uint8_t> key; // Its key: dashio_cert_crypto.hpp's opaque bytes (here the private key, SEC1 DER). Erase it (eraseKey()) once it's been used
    std::vector<uint8_t> ca;  // The DashIO Server CA, DER: an installed one, or the built-in one
    uint32_t generation = 0;  // Changes whenever any of them does, so a modem knows to upload them again
    std::string clientID;     // d-<device ID>
};

// Where the state is kept: NVS on the device (cert_store_nvs.cpp), RAM in the host tests
class CertStore {
public:
    virtual ~CertStore() = default;
    virtual bool load(std::vector<uint8_t> &blob) = 0; // false if there's nothing stored
    virtual bool save(const std::vector<uint8_t> &blob) = 0; // In one step
};

class DashCert {
public:
    // The CRT error codes, in ERR messages and as lastError
    enum Error : uint16_t {
        OK = 0,
        CRT_NOT_SUPPORTED = 400,     // Can't do certificates, or not with that key type
        CRT_KEYGEN_ERR = 401,        // Couldn't make a key pair
        CRT_CSR_ERR = 402,           // Couldn't make the request
        CRT_INVALID = 403,           // Doesn't parse, isn't for our key, or names another device
        CRT_STORE_ERR = 404,         // Couldn't store the key, certificate or CA
        CRT_REFUSED = 410,           // The server won't sign
        CRT_NOT_DUE = 411,           // A renewal before the certificate's last year
        CRT_RATE_LIMIT = 412,        // A request within a minute of the last
        CRT_SERVER_ERR = 413,        // The server couldn't sign it
        CRT_HANDSHAKE_REFUSED = 420, // The broker refused the certificate
        CRT_EXPIRED = 421,           // Expired, by the device's clock
    };

    static constexpr const char *KEY_TYPE = "EC-P256"; // The only key type, as the CRT messages name it

    // Load the stored state. store defaults to NVS; the host tests pass their own. Returns OK, or
    // CRT_NOT_SUPPORTED if the random number generator can't start.
    static Error init(const std::string &deviceID, CertStore *store = nullptr);

    static CertInfo getInfo();
    static CertState state();
    static const char *stateName(CertState state);

    // A PKCS#10 request, DER, for CN d-<device ID>. Makes a key pair first if there's none, or with
    // newKey. A new key is kept beside the one in use, which stays in use until a certificate for the
    // new one is installed; without newKey, an earlier request's key is used again.
    // Returns OK, CRT_KEYGEN_ERR, CRT_CSR_ERR or CRT_STORE_ERR.
    static Error makeRequest(bool newKey, std::vector<uint8_t> &csrDer);

    // Check a certificate, DER, and keep it, with the DashIO Server CA if one is given (empty to keep
    // the one in use). The certificate must parse, carry one of the device's keys (an outstanding
    // request's or the one in use), and name d-<device ID>. PASSWORD moves to PENDING. In CERT it's a
    // renewal: the certificate it replaces, and its key, are kept until confirm(), and rollback()
    // goes back to them. Returns OK, CRT_INVALID or CRT_STORE_ERR.
    static Error install(const std::vector<uint8_t> &crtDer, const std::vector<uint8_t> &caDer = {});

    // PENDING to CERT on the first certificate login. A state other than PASSWORD needs a certificate.
    // Returns OK, CRT_INVALID (no certificate) or CRT_STORE_ERR.
    static Error setState(CertState state);

    // Keep the last error for REQUEST INFO and SVR_STATUS
    static void setLastError(uint16_t code);

    // A renewed certificate has logged in: its predecessor goes, with its key. True if there was one.
    static bool confirm();

    // The broker refused a renewed certificate: go back to its predecessor. Returns OK, or
    // CRT_INVALID if there's none (the certificate in use isn't an untried renewal), or CRT_STORE_ERR.
    static Error rollback();

    // A renewed certificate is installed but hasn't logged in yet
    static bool renewalUntried();

    // Whether this certificate, DER, is the one installed
    static bool isInstalled(const std::vector<uint8_t> &crtDer);

    // Whether to ask for a new certificate: CERT, within windowS of the certificate's expiry by now (epoch s), and
    // no renewal waiting to be tried
    static bool renewalDue(int64_t now, int64_t windowS);

    // A new Dash login from the app: back to PASSWORD, the keys and certificates deleted
    static Error reset();

    // The certificate login, or false in PASSWORD
    static bool getLogin(CertLogin &login);

    // Changes whenever the certificate, key or CA in use does
    static uint32_t generation();

    // DER as PEM: 64-character lines between -----BEGIN <label>----- and -----END <label>-----.
    // The modems take the certificates as "CERTIFICATE" and the key as "EC PRIVATE KEY".
    static std::string toPEM(const char *label, const std::vector<uint8_t> &der);

    // Base64 (RFC 4648, padded, no line breaks), as the CRT messages carry DER
    static std::string base64Encode(const std::vector<uint8_t> &data);
    static bool base64Decode(const std::string &text, std::vector<uint8_t> &data);

    // Overwrite a private key's bytes and empty it
    static void eraseKey(std::vector<uint8_t> &key);

    // An X.509 time as epoch seconds (UTC); public for the tests
    static int64_t toEpoch(int year, int mon, int day, int hour, int min, int sec);
};
