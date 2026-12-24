/*
 DashioS2ESP.cpp - S2, per-device keys through the Dash server (decision 45), ESP32. New in 1.6.0. Only linked into a
 sketch that sets BLE or TCP to DASH_SEC_ENCRYPT_AND_KEY.

 At each MQTT login the device sends a new or unconfirmed key (SEC KEY) on the announce topic; the server echoes it
 once stored, and it becomes the current key. Until then BLE and TCP stay at S1. A new key is made every
 S2_ROTATION_DAYS, once the clock is set (MQTT's enableServerClock()). The keys come from the shared Dashio
 library's DashSecKeys, as in esp-idf-dashio and DashioGeneric.

 The keys are one NVS blob, "keys" in the namespace "dashsec", encrypted under the device's key, as the passwords are
 with DashioProvision::enableEncryption() (DashioDeviceKeyESP.cpp, decision 21). Beside them, "user": the Dash account
 they're for. Another account set from the app over BLE or TCP forgets them at once, and an MQTT login to another
 account (a sketch's new default) at the login; a new key then goes to the new account.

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

#include "DashioESP.h"

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32H2) // MQTT is needed: the H2 has no WiFi

#include "DashioProvisionESP.h"
#include "dashio_s2_esp.h"
#include "dashio_device_key_esp.h"
#include "sec/dashio_sec_arduino.h" // in the shared Dashio library
#include <time.h>

namespace {

constexpr int S2_ROTATION_DAYS = 3;          // A new key every 3 days, as esp-idf-dashio's default

constexpr char KEYS_NAMESPACE[] = "dashsec"; // As esp-idf-dashio
constexpr char KEYS_NAME[] = "keys";
constexpr char USER_NAME[] = "user";
constexpr size_t KEYS_MAX_LEN = 256;         // DashSecKeys's blob is about 150 bytes

class NvsSecKeyStore : public SecKeyStore {
public:
    bool load(std::vector<uint8_t> &blob) override {
        Preferences prefs;
        if (!prefs.begin(KEYS_NAMESPACE, true)) {
            return false; // Nothing saved yet
        }
        blob.resize(KEYS_MAX_LEN);
        size_t len = 0;
        bool stored = prefs.isKey(KEYS_NAME);
        bool ok = stored && dashSealedLoad(prefs, KEYS_NAME, blob.data(), blob.size(), len);
        prefs.end();
        blob.resize(len);
        if (stored && !ok) {
            Serial.println(F("S2: the stored keys couldn't be decrypted: back to S1"));
        }
        return ok;
    }

    bool save(const std::vector<uint8_t> &blob) override {
        Preferences prefs;
        if (!prefs.begin(KEYS_NAMESPACE, false)) {
            return false;
        }
        bool ok = dashSealedSave(prefs, KEYS_NAME, blob.data(), blob.size());
        prefs.end();
        return ok;
    }

    bool erase() override {
        Preferences prefs;
        if (!prefs.begin(KEYS_NAMESPACE, false)) {
            return false;
        }
        bool ok = !prefs.isKey(KEYS_NAME) || prefs.remove(KEYS_NAME);
        prefs.end();
        return ok;
    }
};

// The keys are another account's: forgotten, a pending key too (the old account's server record may have it). Called
// with provisioning's new username (BLE and TCP security see DASHIO before the sketch does), and at each MQTT login,
// for an account set some other way (a sketch's new default). With no account recorded yet, it's only recorded
void checkAccount(const char *username) {
    Preferences prefs;
    if ((username == nullptr) || !prefs.begin(KEYS_NAMESPACE, false)) {
        return;
    }
    String stored = prefs.isKey(USER_NAME) ? prefs.getString(USER_NAME) : String();
    if (stored != username) {
        if ((stored.length() > 0) && DashSecKeys::clear()) {
            Serial.println(F("S2 keys forgotten (a new Dash account): S1 until the server confirms a new key"));
        }
        prefs.putString(USER_NAME, username);
    }
    prefs.end();
}

void accountSetup(const String &username) {
    String stored = username.substring(0, sizeof(DeviceData::dashUserName) - 1); // As provisioning keeps it
    checkAccount(stored.c_str());
}

} // namespace

SecKeyStore *dashSecKeysDefaultStore() {
    static NvsSecKeyStore nvsStore;
    return &nvsStore;
}

void dashEnableS2() {
    static const DashS2Ops s2Ops = {DashSecKeys::s2Active, DashSecKeys::get, DashioMQTT::s2Login,
                                    DashioMQTT::s2Message, accountSetup}; // Constant: no start-up code
    if (dashS2 == nullptr) {
        DashSecKeys::init(dashSecKeysDefaultStore(), S2_ROTATION_DAYS); // Loaded when first needed
        dashS2 = &s2Ops;
    }
}

// SEC KEY on the announce topic, published here so the key isn't printed. Called from onConnected(), in the task
// that owns mqttClient
void DashioMQTT::s2Login(DashioMQTT *mqtt) {
    checkAccount(mqtt->username);
    std::string keyMessage = DashSecKeys::onServerLogin(std::string(mqtt->dashioDevice->deviceID.c_str()), time(nullptr));
    if (keyMessage.empty() || !mqtt->mqttClient.connected()) {
        wipe(keyMessage);
        return;
    }
    String topic = mqtt->dashioDevice->getMQTTTopic(mqtt->username, announce_topic);
    mqtt->mqttClient.publish(topic.c_str(), keyMessage.c_str(), false, mqtt->dataQoS);
    wipe(keyMessage);
    if (mqtt->printMessages) {
        Serial.println(F("S2: key sent to the Dash server (SEC KEY ****)"));
    }
}

// SEC KEY: the server's echo of the device's new key, once it has stored it. Called before handleMessage() prints the
// message, so the key is wiped here; the message then goes on as before S2 (to the sketch's callback, empty)
void DashioMQTT::s2Message(DashioMQTT *mqtt, MessageData *message) {
    if ((message->control != dashSecurity) || (message->idStr != SEC_KEY_ID)) {
        return;
    }
    bool confirmed = DashSecKeys::onServerKey(std::string(message->payloadStr.c_str()), time(nullptr));
    wipe(message->payloadStr);
    if (mqtt->printMessages) {
        Serial.println(confirmed ? F("S2: key confirmed by the Dash server, now at S2")
                                 : F("S2: SEC KEY isn't the pending key, ignored"));
    }
}

bool DashioProvision::forgetS2Keys() {
    bool ok = DashSecKeys::clear();
    Serial.println(ok ? F("S2 keys forgotten: S1 until the Dash server confirms a new key")
                      : F("S2 keys couldn't be erased"));
    return ok;
}

#endif
