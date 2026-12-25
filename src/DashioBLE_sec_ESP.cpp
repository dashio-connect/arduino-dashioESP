/*
 DashioBLE_sec_ESP.cpp - session security S1 and S2 on BLE (DashioBLE::setSecurity()), ESP32. New in 1.6.0.
 Only linked into a sketch that calls setSecurity().

 As esp-idf-dashio's DashBLE and DashioGeneric's DashioBLE: WHO, CONNECT, SEC and ENC are always handled; anything
 else only from an app that has passed the handshake (its BLEclientHolder marked BLE_AUTHENTICATED, which a disconnect
 clears). Replies go in plain text; the app sends what must stay secret (passwords) in ENC. The session code is the
 shared Dashio library's sec/, the crypto DashioESP's sec/sec_crypto_mbedtls.cpp.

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

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S2)

#include "sec/dashio_security.hpp"  // in the shared Dashio library
#include "sec/dashio_sec_arduino.h" // in the shared Dashio library
#include "DashioControls.h"         // in the shared Dashio library
#include "dashio_s2_esp.h"

namespace {
// DashioBLE is used once in a sketch (its client table and parser are static too), so these are kept here, linked
// only with setSecurity()
DashSecurityLevel securityLevel = DASH_SEC_NONE;
DashSecSession *sessions = nullptr; // One per client

// begin(): S2 recommended (decision 16) when this connection has S1 only. H2: S1 is all it can have
void secStarted() {
#ifndef CONFIG_IDF_TARGET_ESP32H2
    if (securityLevel == DASH_SEC_ENCRYPT_ONLY) {
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: BLE uses the built-in key (S1). Call ble_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY) for a key of its own from the Dash server (S2, see the guide)");
    }
#endif
}
} // namespace

void DashioBLE::setSecurityLevel(DashSecurityLevel level) {
#ifdef CONFIG_IDF_TARGET_ESP32H2 // S2's key comes through MQTT, and the H2 has no WiFi
    if (level == DASH_SEC_ENCRYPT_AND_KEY) {
        Serial.println(F("DashioBLE: S2 needs MQTT, so BLE uses S1"));
        level = DASH_SEC_ENCRYPT_ONLY;
    }
#endif
    securityLevel = level;
    if (level == DASH_SEC_NONE) {
        secOps = nullptr;
        return;
    }
    if (sessions == nullptr) {
        sessions = new DashSecSession[maxBLEclients];
    }
    static const DashBleSecOps secOpsOn = {secHandle, secBroadcast, secStarted}; // Constant: no start-up code
    MessageData::controlHook = dashLibraryControl; // SEC and ENC parsed (and DATA, for the layout upload)
    secOps = &secOpsOn;
}

int DashioBLE::clientIndex(uint16_t connHandle) {
    for (int i = 0; i < maxBLEclients; i++) {
        if (bleClients[i].active && (bleClients[i].connectionHandle == connHandle)) {
            return i;
        }
    }
    return -1;
}

#if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
// To one app, in MTU-sized notifications, each waiting for the last to go (as bleNotifyValue(), which notifies every
// connected app)
void DashioBLE::sendTo(int index, const String& message) {
    uint16_t connHandle = bleClients[index].connectionHandle;
    if (printMessages) {
        Serial.println(F("---- BLE Sent ----"));
        Serial.println(message);
    }
    size_t maxMessageLength = NimBLEDevice::getMTU() - 3;
    for (size_t start = 0; start < message.length(); start += maxMessageLength) {
        uint16_t count = 0;
        while (!notificationComplete && (count < 100)) { // At most 0.5 s
            vTaskDelay(5 / portTICK_PERIOD_MS);
            count++;
        }
        notificationComplete = false;
        size_t length = message.length() - start;
        if (length > maxMessageLength) {
            length = maxMessageLength;
        }
        pCharacteristic->notify((const uint8_t *)message.c_str() + start, length, connHandle);
    }
}
#else
void DashioBLE::sendTo(int index, const String& message) {
    sendMessage(&bleClients[index], message, false);
}
#endif

void DashioBLE::secBroadcast(DashioBLE *ble, const String& message) {
    for (int i = 0; i < maxBLEclients; i++) {
        if (bleClients[i].active && (bleClients[i].authState == BLE_AUTHENTICATED)) {
            ble->sendTo(i, message);
        }
    }
}

// fromEncrypted: decrypted from an ENC
void DashioBLE::secHandle(DashioBLE *ble, MessageData *message, bool fromEncrypted) {
    int index = ble->clientIndex(message->connectionHandle);
    if (index < 0) { // Disconnected before its message was handled
        return;
    }
    DashSecSession &session = sessions[index];
    BLEauthState &authState = bleClients[index].authState;
    DashioDevice *device = ble->dashioDevice;

    if (printMessages) {
        if (fromEncrypted) { // By type only: it may hold a password
            Serial.print(F("**** BLE Received (ENC) **** "));
            Serial.println(controlName(device, message->control));
        } else if (message->control != dashEncrypted) {
            Serial.println(message->getReceivedMessageForPrint(controlName(device, message->control)));
        }
    }

    switch (message->control) {
    case who:
        ble->sendTo(index, device->getWhoMessage(dashReportedLevel(securityLevel)));
        break;
    case connect: {
        if (fromEncrypted) {
            break;
        }
        // A new session each CONNECT, its keys in use at once (BLE: an ENC may come before the tag)
        authState = BLE_NOT_AUTH;
        std::string nonceB64, pubB64;
        DashSecKeys::KeySet keys;
        DashSecPassword password = dashConnectPassword(securityLevel, keys); // S2's current key, or the S1 key
        int ret = session.responderConnect(std::string(message->idStr.c_str()), std::string(message->payloadStr.c_str()),
                                           password.password, password.len, false, nonceB64, pubB64);
        keys.wipe();
        ble->sendTo(index, (ret == 0) ? device->getConnectMessage(nonceB64.c_str(), pubB64.c_str())
                                      : device->getSecurityMessage(SEC_TAG_ID, SEC_FAIL));
        if (printMessages) {
            Serial.println((ret == 0) ? F("BLE: key exchange started") : F("BLE: key exchange failed"));
        }
        break;
    }
    case dashSecurity: {
        if (fromEncrypted || (message->idStr != SEC_TAG_ID)) {
            break; // SEC KEY is the Dash server's
        }
        bool verified = dashVerifyTag(session, securityLevel, message->payloadStr);
        authState = verified ? BLE_AUTHENTICATED : BLE_NOT_AUTH;
        if (verified && (dashData != nullptr)) {
            dashData->proved(BLE_CONN); // An app reached the device: new firmware is kept
        }
        ble->sendTo(index, device->getSecurityMessage(SEC_TAG_ID, verified ? SEC_SUCCESS : SEC_FAIL));
        if (printMessages) {
            Serial.println(verified ? F("BLE: authenticated") : F("BLE: tag not verified"));
        }
        break;
    }
    case dashEncrypted: {
        if (fromEncrypted) {
            break;
        }
        std::string plain;
        int ret = session.decryptMessage(std::string(message->deviceID.c_str()), std::string(message->idStr.c_str()),
                                         std::string(message->payloadStr.c_str()),
                                         std::string(message->payloadStr2.c_str()), DASH_SEC_BLE_MAX_PLAINTEXT, plain);
        if (ret != 0) {
            if (printMessages) {
                Serial.print(F("BLE: ENC not decrypted: "));
                Serial.println(ret);
            }
            ble->sendTo(index, device->getSecurityMessage(SEC_ENC_ID, SEC_FAIL));
            break;
        }
        if (dashSecTcpDecryptedAllowed(dashSecMessageControl(plain.data(), plain.size()))) { // Not CONNECT, SEC, ENC
            MessageData decrypted(BLE_CONN);
            if (parseDecrypted(plain, decrypted)) {
                decrypted.connectionHandle = message->connectionHandle;
                secHandle(ble, &decrypted, true);
            }
            wipeFields(decrypted);
        }
        wipe(plain);
        break;
    }
    default:
        if ((authState != BLE_AUTHENTICATED) || !session.isAuthenticated()) {
            if (printMessages) {
                Serial.println(F("BLE: dropped, the app hasn't passed the key exchange"));
            }
            break;
        }
        if ((message->control == config) && (device->configC64Str != nullptr)) {
            ble->sendTo(index, layoutMessage(device, message->idStr)); // Only to the app that asked
        } else if ((dashData != nullptr) && dashData->message(message, ble)) {
            // A firmware update's (every message also shows the connection works)
        } else if (ble->processBLEmessageCallback != nullptr) {
            dashS2CheckProvisioning(message);
            ble->processBLEmessageCallback(message);
        }
        break;
    }
}

#endif
