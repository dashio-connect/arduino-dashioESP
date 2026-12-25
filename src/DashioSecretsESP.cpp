/*
 DashioSecretsESP.cpp - the WiFi and Dash passwords kept encrypted (S4), for DashioProvision on the ESP32.
 New in 1.6.0. Only linked into a sketch that calls DashioProvision::enableEncryption().

 Each password is an NVS blob in the "dashio" namespace ("wifiPassEnc", "dashPassEnc"), encrypted under the device's
 key (DashioDeviceKeyESP.cpp). That stops casual reads and a copied "dashio" namespace, not a full flash dump: only
 flash encryption stops that.

 The WiFi driver keeps a plain copy of the WiFi password (and the PMK made from it) in its own NVS namespace,
 "nvs.net80211", unless told not to (F24). DashioWiFi passes the logins at every begin(), so enableEncryption() turns
 that copy off (WiFi.persistent(false)), and load() erases a copy stored before.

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
#include "dashio_device_key_esp.h"
#include <WiFi.h>
#include "nvs.h"

namespace {

constexpr size_t MAX_SECRET_LEN = 64; // The longest password kept (WiFi)

bool saveSecret(Preferences &prefs, const char *name, const char *value) {
    size_t len = strlen(value);
    return (len <= MAX_SECRET_LEN) && dashSealedSave(prefs, name, (const uint8_t *)value, len);
}

bool loadSecret(Preferences &prefs, const char *name, char *value, size_t size) {
    size_t len = 0;
    bool ok = dashSealedLoad(prefs, name, (uint8_t *)value, size - 1, len); // Room for the terminator
    value[len] = '\0';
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

// The WiFi driver's stored settings are erased if they hold the password ("sta.pswd", "sta.apinfo") or the PMK
// ("sta.apsw"): its other settings are made again at each start, and with WiFi.persistent(false) nothing is stored
void eraseWifiDriverCopy() {
    const char *const WIFI_DRIVER_NAMESPACE = "nvs.net80211";
    static const char *const SECRET_KEYS[] = {"sta.pswd", "sta.apinfo", "sta.apsw"};
    nvs_handle_t handle;
    if (nvs_open(WIFI_DRIVER_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return; // Nothing stored
    }
    bool found = false;
    for (const char *key : SECRET_KEYS) {
        nvs_type_t type;
        found = found || (nvs_find_key(handle, key, &type) == ESP_OK);
    }
    nvs_close(handle);
    if (found && (nvs_open(WIFI_DRIVER_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK)) {
        bool erased = (nvs_erase_all(handle) == ESP_OK) && (nvs_commit(handle) == ESP_OK);
        nvs_close(handle);
        Serial.println(erased ? F("The WiFi driver's stored copy of the WiFi password erased")
                              : F("The WiFi driver's stored copy of the WiFi password couldn't be erased"));
    }
}

// prefs is open read-only, so plain copies are moved over with a second handle on the same namespace
void loadPasswords(Preferences &prefs, DeviceData &deviceData) {
    eraseWifiDriverCopy();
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
        if (writer.begin(DASH_PREFS_NAMESPACE, false)) {
            savePasswords(writer, deviceData.wifiPassword, deviceData.dashPassword);
            writer.end();
            Serial.println(F("Passwords now stored encrypted"));
        }
    }
}

const DashSecretOps secretOpsAesGcm = {savePasswords, loadPasswords};

} // namespace

void DashioProvision::enableEncryption() {
    WiFi.persistent(false); // The WiFi driver keeps no plain copy of the password (F24)
    secretOps = &secretOpsAesGcm;
}

#endif
