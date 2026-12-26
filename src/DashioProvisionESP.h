/*
 DashioProvisioningESP.h - Library for storing and retrieving provisioning data
 and credentials for ESP32 & ESP8266 development boards.
 Created by C. Tuffnell, Dashio Connect Limited

 For ESP32 vist: https://dashio.io/guide-arduino-esp32/
 and for ESP8266 visit: https://dashio.io/guide-arduino-esp8266/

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

#ifndef DashioProvisionESP_h
#define DashioProvisionESP_h

#include "Arduino.h"
#include "Dashio.h"
#include "DashioControls.h"
#include <Preferences.h>

// The Preferences (NVS) namespace of the provisioning and the library's other saved settings. Never changes: devices
// in the field would lose their settings
#define DASH_PREFS_NAMESPACE "dashio"

struct DeviceData {
    char deviceName[32 + 1];
    char wifiSSID[32 + 1];
    char wifiPassword[64 + 1];
    char dashUserName[32 + 1];
    char dashPassword[32 + 1];
    uint16_t tcpPort = DEFAULT_TCP_PORT;
    char saved;
};

#ifdef ESP32
// The passwords' storage when encryption is on: set by enableEncryption() (DashioSecretsESP.cpp), so a sketch that
// doesn't call it carries none of it and keeps the plain storage it had. save takes Preferences open on "dashio" for
// writing, load open read-only (it moves plain passwords over with a handle of its own).
struct DashSecretOps {
    void (*save)(Preferences &prefs, const char *wifiPassword, const char *dashPassword);
    void (*load)(Preferences &prefs, DeviceData &deviceData);
};
#endif

// New in 1.6.0. Erases everything the device has stored and restarts. On the ESP32: the whole NVS partition, so the
// provisioning (name, WiFi, Dash login), the passwords' key, S2's keys, BLE bonds and the sketch's own Preferences
// too. On the ESP8266: the provisioning and the WiFi settings. The firmware stays. For a sketch's own reset, e.g. a
// long button press. The Dash app's factory reset (RST FRST) calls it after dashProvision.enableReset()
void dashFactoryReset();

class DashioProvision {
public:
    DashioDevice *dashioDevice = nullptr;
    Preferences preferences;

    char wifiSSID[32 + 1] = "\0";
    char wifiPassword[64 + 1] = "\0";
    char dashUserName[32 + 1] = "\0";
    char dashPassword[32 + 1] = "\0";
    uint16_t tcpPort = DEFAULT_TCP_PORT;

    DashioProvision(DashioDevice *_dashioDevice);
    void load(void (*_onProvisionCallback)(ConnectionType connectionType, const String& message, bool commsChanged));
    void load(DeviceData *defaultDeviceData, void (*_onProvisionCallback)(ConnectionType connectionType, const String& message, bool commsChanged));
    void save();
    // Handles the provisioning messages: NAME, WIFI, DASHIO, TCP. New in 1.6.0: RST and RST FRST after
    // enableReset(); PROV, the app's provisioning menu, for the library's own settings (BLE Button Enable,
    // ble_con.enableButton())
    void processMessage(MessageData *connection);
    // New in 1.6.0. processMessage() handles the app's reset and factory reset: RST (replies, then restarts 2 s
    // later) and RST FRST (replies, then dashFactoryReset() 2 s later). For a sketch that passes them on (no
    // case resetDevice of its own). Without it they're left to the sketch, as before
    void enableReset();
    // New in 1.6.0. The app's provisioning menu (PROV) reaches the sketch's callback as provisionDevice, for a sketch
    // with settings of its own there. ble_con.enableButton() and the other features that read messages of their own
    // turn it on too. Inline, so a sketch that doesn't call it has none of it
    void enableProvisioningMenu() {
        MessageData::controlHook = dashLibraryControl;
    }
    // The library's own settings in the provisioning menu (PROV): set by the feature that has one. Returns the reply
    // (a setting's value when the menu opens, or that it was set), or nothing. Not for sketches
#ifdef ESP32
    static String (*settingHook)(MessageData *messageData);
    // A new Dash login from the app (DASHIO), after it's saved: set by mqtt_con.enableCertificates(dashProvision), so
    // the device starts again on the password, with a new key. Not for sketches
    static void (*dashLoginHook)();
#endif
    void setTCPport(const String &portStr);
#ifdef ESP32
    // New in 1.6.0. Keeps the WiFi and Dash passwords encrypted (AES-256-GCM) under a random key made for this device
    // and kept apart from them. Call in setup(), before load(). Passwords already stored are encrypted at the next
    // load(), and the WiFi driver's own plain copy of the WiFi password is turned off (WiFi.persistent(false)) and
    // erased: call it before anything starts the WiFi. The device name, WiFi SSID and Dash username stay as they are.
    // A sketch rebuilt without this call finds no passwords and needs provisioning again. It stops casual reads of the
    // flash, not a full flash dump: see the guide.
    void enableEncryption();
    // New in 1.6.0. Forgets S2's keys (e.g. on a long button press, if the owner has lost the Dash account): back to S1
    // until the Dash server confirms a new key. Only for a sketch with S2 (setSecurity(DASH_SEC_ENCRYPT_AND_KEY)).
#ifndef CONFIG_IDF_TARGET_ESP32H2
    bool forgetS2Keys();
#endif
#endif

private:
#ifdef ESP32
    const DashSecretOps *secretOps = nullptr;
#endif
    void (*onProvisionCallback)(ConnectionType connectionType, const String& message, bool commsChanged) = nullptr;
    void (*resetHook)(DashioProvision *provision, MessageData *messageData) = nullptr; // Set by enableReset()
    static void handleReset(DashioProvision *provision, MessageData *messageData);

    void load();
    void update(DeviceData *deviceData);
    String defaultName = ((char *)0); // The name before load(): NAME ? goes back to it, as does a new device type
};

#endif
#endif
