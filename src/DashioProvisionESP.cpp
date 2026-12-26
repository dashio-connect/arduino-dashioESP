/*
 MIT License

 Copyright (c) 2021 Craig Tuffnell, DashIO Connect Limited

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

#if defined ESP32 || defined ESP8266

#include "DashioProvisionESP.h"
#ifdef ESP32
#include <nvs_flash.h>
#include <esp_timer.h>
#else
extern "C" {
#include <osapi.h>
#include <user_interface.h>
}
#endif

#ifdef ESP32
void dashSecurityWarning(bool &warned, const char *text); // DashioESP.cpp (declared in DashioESP.h)
#endif

#ifdef ESP32
String (*DashioProvision::settingHook)(MessageData *messageData) = nullptr;
void (*DashioProvision::dashLoginHook)() = nullptr;
#endif

// Everything the device has stored (dashFactoryReset())
static void eraseStored() {
#ifdef ESP32
    nvs_flash_erase(); // The whole NVS partition; it closes its handles first
#else
    Preferences preferences;
    if (preferences.begin(DASH_PREFS_NAMESPACE, false)) {
        preferences.clear();
        preferences.end();
    }
    ESP.eraseConfig(); // The WiFi settings the SDK keeps
#endif
}

void dashFactoryReset() {
    Serial.println(F("Factory reset: erasing everything stored, then restarting"));
    eraseStored();
    ESP.restart();
}

// RST and RST FRST (enableReset()): the reply goes first. A timer, so the connections keep running (an MQTT reply is
// sent from run() or its task) instead of a delay in the callback. The chip's own timer rather than Ticker and its
// std::function
#ifdef ESP32
static volatile bool factoryResetPending = false;

static void restartNow(void *arg) {
    if (factoryResetPending) {
        dashFactoryReset(); // Here, so the reply has gone first, and the erase comes just before the restart
    } else {
        ESP.restart();
    }
}

static void restartLater(bool factoryReset) {
    static esp_timer_handle_t restartTimer = nullptr;
    factoryResetPending = factoryReset;
    if (restartTimer == nullptr) {
        esp_timer_create_args_t args = {};
        args.callback = &restartNow;
        args.name = "dashRestart";
        esp_timer_create(&args, &restartTimer);
    }
    esp_timer_stop(restartTimer);
    esp_timer_start_once(restartTimer, 2000 * 1000);
}
#else
static void restartNow(void *arg) {
    system_restart(); // The SDK's: restarts once the callback returns (ESP.restart() mustn't be called from a timer)
}

static void restartLater(bool factoryReset) {
    static os_timer_t restartTimer;
    if (factoryReset) { // Here rather than in the timer's callback, where file and flash writes aren't allowed
        Serial.println(F("Factory reset: erasing everything stored"));
        eraseStored();
    }
    os_timer_disarm(&restartTimer);
    os_timer_setfn(&restartTimer, &restartNow, nullptr);
    os_timer_arm(&restartTimer, 2000, false);
}
#endif

DashioProvision::DashioProvision(DashioDevice *_dashioDevice) {
    dashioDevice = _dashioDevice;
}

void DashioProvision::load(void (*_onProvisionCallback)(ConnectionType connectionType, const String& message, bool commsChanged)) {
    onProvisionCallback = _onProvisionCallback;
    load();
}

void DashioProvision::load(DeviceData *defaultDeviceData, void (*_onProvisionCallback)(ConnectionType connectionType, const String& message, bool commsChanged)) {
    onProvisionCallback = _onProvisionCallback;
    update(defaultDeviceData);
    load();
}

// Cut to the buffer (F16): a longer field from the app wrote past it, and a size one short dropped the last
// character of a full-length one when read back
#define COPY_FIELD(dest, str) (str).toCharArray((dest), sizeof(dest))
static const unsigned int DEVICE_NAME_MAX = sizeof(DeviceData::deviceName) - 1;

// A password is never printed: **** if one is set, else nothing
static void printPassword(const char *password) {
    Serial.println((password[0] != '\0') ? F("****") : F(""));
}

void DashioProvision::processMessage(MessageData *messageData) {
    switch (messageData->control) {
    case deviceName:
        if (messageData->idStr == "?") { // The default name back
            dashioDevice->name = defaultName;
            save();
            Serial.print(F("Device Name back to the default: "));
            Serial.println(dashioDevice->name);
        } else if (messageData->idStr != "") {
            dashioDevice->name = messageData->idStr;
            if (dashioDevice->name.length() > DEVICE_NAME_MAX) { // As it's read back, so it's the same after a reset
                dashioDevice->name.remove(DEVICE_NAME_MAX);
            }
            save();
            Serial.print(F("Updated Device Name: "));
            Serial.println(dashioDevice->name);
        }
        if (onProvisionCallback != NULL) {
            onProvisionCallback(messageData->connectionType, dashioDevice->getDeviceNameMessage(), false);
        }
        break;
    case wifiSetup:
        COPY_FIELD(wifiSSID, messageData->payloadStr);
        COPY_FIELD(wifiPassword, messageData->payloadStr2);
        save();
        Serial.print(F("Updated WIFI SSID: "));
        Serial.println(wifiSSID);
        Serial.print(F("Updated WIFI Password: "));
        printPassword(wifiPassword);
        if (onProvisionCallback != NULL) {
            onProvisionCallback(messageData->connectionType, dashioDevice->getWifiUpdateAckMessage(), true);
        }
        break;
    case dashioSetup:
        COPY_FIELD(dashUserName, messageData->idStr);
        COPY_FIELD(dashPassword, messageData->payloadStr);
        save();
#ifdef ESP32
        if (dashLoginHook != nullptr) {
            dashLoginHook(); // Certificates: back to the password login
        }
#endif
        Serial.print(F("Updated Dash username: "));
        Serial.println(dashUserName);
        Serial.print(F("Updated Dash Password: "));
        printPassword(dashPassword);
        if (onProvisionCallback != NULL) {
            onProvisionCallback(messageData->connectionType, dashioDevice->getDashioUpdateAckMessage(), true);
        }
        break;
    case tcpSetup:
            setTCPport(messageData->idStr);
        break;
#ifdef ESP32
    case provisionDevice: // The library's settings: only BLE Button Enable (ESP32), so not on the ESP8266
        if (settingHook != nullptr) {
            String reply = settingHook(messageData);
            if ((reply.length() > 0) && (onProvisionCallback != NULL)) {
                onProvisionCallback(messageData->connectionType, reply, false);
            }
        }
        break;
#endif
    case resetDevice:
        if (resetHook != nullptr) {
            resetHook(this, messageData);
        }
        break;
    default:
        break;
    }
}

void DashioProvision::handleReset(DashioProvision *provision, MessageData *messageData) {
    bool factoryReset = (messageData->idStr == "FRST");
    Serial.println(factoryReset ? F("Factory reset in 2 s") : F("Restarting in 2 s"));
    if (provision->onProvisionCallback != NULL) {
        provision->onProvisionCallback(messageData->connectionType, provision->dashioDevice->getResetDeviceMessage(factoryReset ? "FRST" : ""), false);
    }
    restartLater(factoryReset);
}

void DashioProvision::enableReset() {
    resetHook = &handleReset;
}

void DashioProvision::setTCPport(const String &portStr) {
    int newTCPport = portStr.toInt();
    if (newTCPport > 1000) {
        tcpPort = newTCPport;
        save();
        Serial.print(F("TCP port changed to "));
        Serial.println(tcpPort);
    }
}

void DashioProvision::update(DeviceData *deviceData) {
    dashioDevice->name = String(deviceData->deviceName);
    strcpy(wifiSSID,     deviceData->wifiSSID);
    strcpy(wifiPassword, deviceData->wifiPassword);
    strcpy(dashUserName, deviceData->dashUserName);
    strcpy(dashPassword, deviceData->dashPassword);
    tcpPort = deviceData->tcpPort;
}

void DashioProvision::save() {
    Serial.println(F("Saving user setup"));
    
    preferences.begin(DASH_PREFS_NAMESPACE, false);
    preferences.putChar("stored", 'Y');
    preferences.putString("deviceName", dashioDevice->name);
    preferences.putString("deviceType", dashioDevice->type);
    preferences.putString("wifiSSID", String(wifiSSID));
    preferences.putString("dashUserName", String(dashUserName));
#ifdef ESP32
    if (secretOps != nullptr) {
        secretOps->save(preferences, wifiPassword, dashPassword);
    } else
#endif
    {
        preferences.putString("wifiPassword", String(wifiPassword));
        preferences.putString("dashPassword", String(dashPassword));
    }
    preferences.putInt("tcpPort", tcpPort);
    preferences.end();
}

void DashioProvision::load() {
    if (defaultName.length() == 0) { // The sketch's (DeviceData's, or the DashDevice's) before a stored one replaces it
        defaultName = (dashioDevice->name.length() > 0) ? dashioDevice->name : String(F(DEFAULT_DEVICE_NAME));
    }
    DeviceData deviceDataRead;
    preferences.begin(DASH_PREFS_NAMESPACE, true);
    deviceDataRead.saved = preferences.getChar("stored", 'N');
    String storedType = preferences.getString("deviceType", "");
    String str = preferences.getString("deviceName", "");
    COPY_FIELD(deviceDataRead.deviceName, str);
    if (str.length() > 0) {
        dashioDevice->name = str;
    }

    str = preferences.getString("wifiSSID", "");
    COPY_FIELD(deviceDataRead.wifiSSID, str);
    
    str = preferences.getString("dashUserName", "");
    COPY_FIELD(deviceDataRead.dashUserName, str);

#ifdef ESP32
    if (secretOps != nullptr) {
        secretOps->load(preferences, deviceDataRead);
    } else
#endif
    {
#ifdef ESP32
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: the WiFi and Dash passwords are stored unencrypted. Call dashProvision.enableEncryption() before load() to encrypt them (see the guide)");
#endif
        str = preferences.getString("wifiPassword", "");
        COPY_FIELD(deviceDataRead.wifiPassword, str);

        str = preferences.getString("dashPassword", "");
        COPY_FIELD(deviceDataRead.dashPassword, str);
    }
    
    deviceDataRead.tcpPort = preferences.getInt("tcpPort", DEFAULT_TCP_PORT);
    preferences.end();

    if (deviceDataRead.saved != 'Y') {
        save();
        Serial.println(F("User setup DEFAULTS used!"));
    } else {
        update(&deviceDataRead);
        Serial.println(F("User setup read from EEPROM"));
        if (storedType != dashioDevice->type) {
            // Firmware of another device type: a name set from the app was for the old product. A device with no type
            // stored (from an earlier release) keeps its name. The logins are kept
            if (storedType.length() > 0) {
                dashioDevice->name = defaultName;
                Serial.println(F("New device type: the device name is back to the default"));
            }
            save();
        }
    }
    
    Serial.print(F("Device Name: "));
    Serial.println(dashioDevice->name);
    Serial.print(F("WiFi SSID: "));
    Serial.println(wifiSSID);
    Serial.print(F("WiFi password: "));
    printPassword(wifiPassword);
    Serial.print(F("Dash username: "));
    Serial.println(dashUserName);
    Serial.print(F("Dash password: "));
    printPassword(dashPassword);
    Serial.print(F("TCP port: "));
    Serial.println(deviceDataRead.tcpPort);
}

#endif
