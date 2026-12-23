/*
 DashioSecretsESP.cpp - the WiFi and Dash passwords kept encrypted (S4), for DashioProvision on the ESP32.
 New in 1.6.0. Only linked into a sketch that calls DashioProvision::enableEncryption().

 Each password is an NVS blob in the "dashio" namespace: a format byte, a 12-byte random nonce, the 16-byte GCM tag and
 the ciphertext, encrypted with AES-256-GCM under the device's key, with the blob's NVS key name as additional data (so
 one blob can't be swapped for another). The device's key is 32 random bytes made on first use and kept in its own
 namespace, "dashkey". That stops casual reads and a copied "dashio" namespace, not a full flash dump: only flash
 encryption stops that.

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

#ifdef ESP32

#include "DashioProvisionESP.h"
#include "sec/dashio_sec_crypto.hpp" // in the shared Dashio library

namespace {

constexpr char KEY_NAMESPACE[] = "dashkey";
constexpr char KEY_NAME[] = "secrets";
constexpr uint8_t BLOB_FORMAT = 1;
constexpr size_t NONCE_LEN = 12;
constexpr size_t TAG_LEN = 16;
constexpr size_t HEADER_LEN = 1 + NONCE_LEN + TAG_LEN;
constexpr size_t MAX_SECRET_LEN = 64; // The longest password kept (WiFi)

// The device's key, read from its namespace; made and stored first if there's none and create is true
bool getDeviceKey(uint8_t key[DASH_SEC_AES256_KEY_LEN], bool create) {
    Preferences keyPrefs;
    if (!keyPrefs.begin(KEY_NAMESPACE, false)) {
        return false;
    }
    bool ok = keyPrefs.isKey(KEY_NAME) && (keyPrefs.getBytesLength(KEY_NAME) == DASH_SEC_AES256_KEY_LEN) &&
              (keyPrefs.getBytes(KEY_NAME, key, DASH_SEC_AES256_KEY_LEN) == DASH_SEC_AES256_KEY_LEN);
    if (!ok && create && !keyPrefs.isKey(KEY_NAME)) { // Never replace a key that's there but unreadable
        ok = dashSecRandom(key, DASH_SEC_AES256_KEY_LEN) &&
             (keyPrefs.putBytes(KEY_NAME, key, DASH_SEC_AES256_KEY_LEN) == DASH_SEC_AES256_KEY_LEN);
    }
    keyPrefs.end();
    if (!ok) {
        dashSecZero(key, DASH_SEC_AES256_KEY_LEN);
    }
    return ok;
}

bool saveSecret(Preferences &prefs, const char *name, const char *value) {
    size_t len = strlen(value);
    if (len > MAX_SECRET_LEN) {
        return false;
    }
    uint8_t key[DASH_SEC_AES256_KEY_LEN];
    if (!getDeviceKey(key, true)) {
        return false;
    }
    uint8_t blob[HEADER_LEN + MAX_SECRET_LEN];
    blob[0] = BLOB_FORMAT;
    uint8_t *nonce = blob + 1;
    uint8_t *tag = nonce + NONCE_LEN;
    uint8_t *cipher = tag + TAG_LEN;
    bool ok = dashSecRandom(nonce, NONCE_LEN) &&
              (dashSecAesGcmEncrypt(key, nonce, NONCE_LEN, (const uint8_t *)name, strlen(name), (const uint8_t *)value,
                                    len, cipher, tag, TAG_LEN) == 0) &&
              (prefs.putBytes(name, blob, HEADER_LEN + len) == HEADER_LEN + len);
    dashSecZero(key, sizeof(key));
    return ok;
}

bool loadSecret(Preferences &prefs, const char *name, char *value, size_t size) {
    value[0] = '\0';
    size_t blobLen = prefs.isKey(name) ? prefs.getBytesLength(name) : 0;
    if ((blobLen < HEADER_LEN) || (blobLen > HEADER_LEN + MAX_SECRET_LEN) || (blobLen - HEADER_LEN >= size)) {
        return false;
    }
    uint8_t blob[HEADER_LEN + MAX_SECRET_LEN];
    uint8_t key[DASH_SEC_AES256_KEY_LEN];
    if ((prefs.getBytes(name, blob, blobLen) != blobLen) || (blob[0] != BLOB_FORMAT) || !getDeviceKey(key, false)) {
        return false;
    }
    size_t len = blobLen - HEADER_LEN;
    const uint8_t *nonce = blob + 1;
    const uint8_t *tag = nonce + NONCE_LEN;
    bool ok = dashSecAesGcmDecrypt(key, nonce, NONCE_LEN, (const uint8_t *)name, strlen(name), tag, TAG_LEN,
                                   tag + TAG_LEN, len, (uint8_t *)value) == 0;
    dashSecZero(key, sizeof(key));
    value[ok ? len : 0] = '\0';
    if (!ok) {
        dashSecZero(value, size);
    }
    return ok;
}

// The plain keys keep their pre-1.6.0 names. NVS keys are 15 characters at most
constexpr char WIFI_PLAIN_KEY[] = "wifiPassword";
constexpr char DASH_PLAIN_KEY[] = "dashPassword";
constexpr char WIFI_ENC_KEY[] = "wifiPassEnc";
constexpr char DASH_ENC_KEY[] = "dashPassEnc";

// The plain copy goes once the encrypted one is stored; if encrypting fails, nothing changes
void savePassword(Preferences &prefs, const char *plainKey, const char *encKey, const char *value) {
    if (!saveSecret(prefs, encKey, value)) {
        Serial.println(F("Password not saved: encrypting it failed"));
        return;
    }
    if (prefs.isKey(plainKey)) {
        prefs.remove(plainKey);
    }
}

void savePasswords(Preferences &prefs, const char *wifiPassword, const char *dashPassword) {
    savePassword(prefs, WIFI_PLAIN_KEY, WIFI_ENC_KEY, wifiPassword);
    savePassword(prefs, DASH_PLAIN_KEY, DASH_ENC_KEY, dashPassword);
}

// A plain password that isn't empty is the newest: saving with encryption on removes the plain copy, so one is only
// there from before encryption was turned on, or from provisioning while the sketch was built without it. An empty
// one (a sketch built without encryption saving a name or port change) leaves the encrypted copy in use. Either way
// a plain copy means a save, to encrypt it or remove it. False if an encrypted copy wouldn't decrypt.
bool loadPassword(Preferences &prefs, const char *plainKey, const char *encKey, char *value, size_t size,
                  bool &saveNeeded) {
    value[0] = '\0';
    if (prefs.isKey(plainKey)) {
        saveNeeded = true;
        String plain = prefs.getString(plainKey, "");
        if (plain.length() > 0) {
            plain.toCharArray(value, size);
            return true;
        }
    }
    return !prefs.isKey(encKey) || loadSecret(prefs, encKey, value, size);
}

// prefs is open read-only, so plain copies are moved over with a second handle on the same namespace
void loadPasswords(Preferences &prefs, DeviceData &deviceData) {
    bool saveNeeded = false;
    bool wifiOk = loadPassword(prefs, WIFI_PLAIN_KEY, WIFI_ENC_KEY, deviceData.wifiPassword,
                               sizeof(deviceData.wifiPassword), saveNeeded);
    bool dashOk = loadPassword(prefs, DASH_PLAIN_KEY, DASH_ENC_KEY, deviceData.dashPassword,
                               sizeof(deviceData.dashPassword), saveNeeded);
    if (!wifiOk || !dashOk) {
        Serial.println(F("A stored password couldn't be decrypted: provision the device again"));
    }
    if (saveNeeded) {
        Preferences writer;
        if (writer.begin("dashio", false)) {
            savePasswords(writer, deviceData.wifiPassword, deviceData.dashPassword);
            writer.end();
            Serial.println(F("Passwords now stored encrypted"));
        }
    }
}

const DashSecretOps secretOpsAesGcm = {savePasswords, loadPasswords};

} // namespace

void DashioProvision::enableEncryption() {
    secretOps = &secretOpsAesGcm;
}

#endif
