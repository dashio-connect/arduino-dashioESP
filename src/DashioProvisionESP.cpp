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
void dashSecurityWarning(bool &warned, const char *text); // DashioESP.cpp (declared in DashioESP.h)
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
        if (messageData->idStr != "") {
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
    default:
        break;
    }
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
    
    preferences.begin("dashio", false);
    preferences.putChar("stored", 'Y');
    preferences.putString("deviceName", dashioDevice->name);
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
    DeviceData deviceDataRead;
    preferences.begin("dashio", true);
    deviceDataRead.saved = preferences.getChar("stored", 'N');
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
