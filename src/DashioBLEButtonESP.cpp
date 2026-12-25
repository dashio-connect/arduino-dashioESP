/*
 DashioBLEButtonESP.cpp - DashioBLE::enableButton(): BLE Button Enable (BBE), the Dash app's setting, and the button.
 Created by C. Tuffnell, Dashio Connect Limited

 For more information, visit: https://dashio.io/documents/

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

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S2)

#include "DashioESP.h"
#include "DashioProvisionESP.h"
#include "DashioControls.h"

// As zephyr-dashio's dashio_button.c: while BLE Button Enable is on, BLE is off until a press turns it on for the
// timeout, and for that long after the last phone disconnects; a press while it's on turns it off. "Off" is not
// advertising (and no phone connected): the BLE stack keeps running, so macAddress() works and nothing restarts it.

extern "C" volatile bool dash_ble_advertising; // DashioESP.cpp

static const unsigned long DEBOUNCE_MS = 30;
static const unsigned long FACTORY_RESET_HOLD_MS = 10000;
static const char *BBE_ID = "BBE";
static const char *BBE_KEY = "bbe"; // In the provisioning's Preferences namespace, DASH_PREFS_NAMESPACE

struct BleButton {
    int pin = -1;
    unsigned long timeoutMs = 30000;
    bool holdToFactoryReset = false;
    volatile bool bbeOn = false;      // The setting
    volatile bool bbeChanged = false; // The app set it (from whichever task runs the callback): applied in run()
    volatile bool pressed = false;    // A press to act on: the pin's, or buttonPressed()
    bool bleOn = true;
    unsigned long offAtMs = 0;
    bool lastRead = false;            // The pin, pressed or not, before debouncing
    unsigned long changedMs = 0;
    bool down = false;                // Debounced
    unsigned long downMs = 0;
    bool resetting = false;
};

static BleButton *bleButton = nullptr; // Allocated by enableButton(): not a global object, so only that sketch has it
static DashioBLE *buttonBle = nullptr;

void DashioBLE::buttonBleOn(DashioBLE *ble, unsigned long now) {
    bleButton->bleOn = true;
    bleButton->offAtMs = now + bleButton->timeoutMs;
    ble->setAdvertising(true);
    Serial.print(F("BLE on for "));
    Serial.print(bleButton->timeoutMs / 1000);
    Serial.println(F(" s"));
}

void DashioBLE::buttonBleOff(DashioBLE *ble, bool disconnect) {
    bleButton->bleOn = false;
    ble->setAdvertising(false);
    if (disconnect) {
        ble->disconnectAll();
    }
    Serial.println(F("BLE off until the button is pressed"));
}

void DashioBLE::buttonTick(DashioBLE *ble) {
    BleButton &b = *bleButton;
    unsigned long now = millis();

    if (b.pin >= 0) {
        bool down = (digitalRead(b.pin) == LOW);
        if (down != b.lastRead) {
            b.lastRead = down;
            b.changedMs = now;
        } else if ((down != b.down) && (now - b.changedMs >= DEBOUNCE_MS)) {
            b.down = down;
            if (down) {
                b.downMs = now;
            } else if (!b.resetting) {
                b.pressed = true; // Acted on at the release, so a hold to factory reset doesn't turn BLE on or off first
            }
        }
        if (b.down && b.holdToFactoryReset && !b.resetting && (now - b.downMs >= FACTORY_RESET_HOLD_MS)) {
            b.resetting = true;
            Serial.println(F("Button held 10 s"));
            dashFactoryReset();
        }
    }

    if (b.bbeChanged) {
        b.bbeChanged = false;
        if (b.bbeOn) { // BLE stays on for now: off once the time is up with no phone connected
            b.offAtMs = now + b.timeoutMs;
            Serial.println(F("BLE Button Enable on"));
        } else {
            Serial.println(F("BLE Button Enable off: BLE always on"));
            if (!b.bleOn) {
                b.bleOn = true;
                ble->setAdvertising(true);
            }
        }
    }

    if (b.pressed) {
        b.pressed = false;
        if (!b.bbeOn) {
            Serial.println(F("Button: BLE Button Enable is off, so BLE stays on"));
        } else if (b.bleOn) {
            buttonBleOff(ble, true);
        } else {
            buttonBleOn(ble, now);
        }
    }

    if (b.bbeOn && b.bleOn) {
        if (ble->isConnected()) {
            b.offAtMs = now + b.timeoutMs; // The time starts again from the last disconnect
        } else if ((long)(now - b.offAtMs) >= 0) {
            buttonBleOff(ble, false);
        }
    }
}

// PROV, through dashProvision.processMessage(): the menu opened (\t<id>\tPROV\n: the setting's value), or the
// setting changed (\t<id>\tPROV\tBBE\t<ON|OFF>\n: saved, and the reply that it was set). Anything else: no reply
static String bbeSetting(MessageData *messageData) {
    DashioDevice *device = buttonBle->dashioDevice;
    if (messageData->idStr.length() == 0) {
        return device->getProvisioningMessage(BBE_ID, bleButton->bbeOn ? "ON" : "OFF");
    }
    if (messageData->idStr != BBE_ID) {
        return "";
    }
    bool on;
    if (messageData->payloadStr == "ON") {
        on = true;
    } else if (messageData->payloadStr == "OFF") {
        on = false;
    } else { // A number, as esp-idf-dashio takes: 0 is off
        char *end = nullptr;
        unsigned long value = strtoul(messageData->payloadStr.c_str(), &end, 10);
        if ((messageData->payloadStr.length() == 0) || (*end != '\0')) {
            return ""; // Not acknowledged, so the app shows it wasn't set
        }
        on = (value > 0);
    }
    Preferences preferences;
    preferences.begin(DASH_PREFS_NAMESPACE, false);
    preferences.putBool(BBE_KEY, on);
    preferences.end();
    bleButton->bbeOn = on;
    bleButton->bbeChanged = true;
    return device->getProvisioningMessage(BBE_ID);
}

void DashioBLE::enableButton(int pin, bool defaultOn, uint16_t timeoutS, bool holdToFactoryReset) {
    if (bleButton == nullptr) {
        bleButton = new BleButton();
    }
    buttonBle = this;
    bleButton->pin = pin;
    bleButton->timeoutMs = ((timeoutS > 0) ? timeoutS : 30) * 1000UL;
    bleButton->holdToFactoryReset = holdToFactoryReset;
    if (pin >= 0) {
        pinMode(pin, INPUT_PULLUP);
    }

    Preferences preferences;
    preferences.begin(DASH_PREFS_NAMESPACE, true);
    bleButton->bbeOn = preferences.getBool(BBE_KEY, defaultOn);
    preferences.end();

    bleButton->bleOn = !bleButton->bbeOn;
    dash_ble_advertising = bleButton->bleOn; // Before begin(), which then advertises or not
    Serial.println(bleButton->bbeOn ? F("BLE Button Enable on: BLE off until the button is pressed") : F("BLE Button Enable off: BLE always on"));

    MessageData::controlHook = dashLibraryControl; // PROV reaches the sketch, and dashProvision
    DashioProvision::settingHook = &bbeSetting;
    buttonHook = &buttonTick;
}

void DashioBLE::buttonPressed() {
    if (bleButton != nullptr) {
        bleButton->pressed = true;
    }
}

bool DashioBLE::isOn() {
    return (bleButton == nullptr) || bleButton->bleOn;
}

#endif
