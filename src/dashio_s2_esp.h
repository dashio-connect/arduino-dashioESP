/*
 dashio_s2_esp.h - DashioESP's own: S2, per-device keys through the Dash server, ESP32. New in 1.6.0.

 Reached only through dashS2, set by dashEnableS2() (DashioS2ESP.cpp) when BLE or TCP is set to S2, so a sketch
 without S2 carries none of it. Not for sketches: the names here may change.

 MIT License, Copyright (c) 2026 Craig Tuffnell, DashIO Connect Limited (see DashioESP.h)
*/

#ifndef DASHIO_S2_ESP_H
#define DASHIO_S2_ESP_H

#ifdef ESP32

#include "DashioESP.h"
#include "sec/dashio_security.hpp" // in the shared Dashio library
#include "sec/dashio_sec_keys.hpp" // in the shared Dashio library

struct DashS2Ops {
    bool (*active)();                                    // A key confirmed by the Dash server
    bool (*getKeys)(DashSecKeys::KeySet &keys);          // false until then
    void (*login)(DashioMQTT *mqtt);                     // Logged in to the server: sends a new or unconfirmed key
    void (*mqttMessage)(DashioMQTT *mqtt, MessageData *message); // Every MQTT message: takes SEC KEY, the key wiped
    void (*accountSetup)(const String &username);        // Provisioning's DASHIO: another account forgets the keys
};

// A message for the sketch from BLE or TCP security: provisioning's DASHIO for another account forgets S2's keys
// before the sketch's callback saves it, so the old account's apps can't connect even if the new login fails
inline void dashS2CheckProvisioning(MessageData *message) {
    if ((message->control == dashioSetup) && (dashS2 != nullptr)) {
        dashS2->accountSetup(message->idStr);
    }
}

// What WHO reports: S2 only once the Dash server has confirmed a key, S1 until then
inline DashSecurityLevel dashReportedLevel(DashSecurityLevel configured) {
    if ((configured == DASH_SEC_ENCRYPT_AND_KEY) && ((dashS2 == nullptr) || !dashS2->active())) {
        return DASH_SEC_ENCRYPT_ONLY;
    }
    return configured;
}

// The password for CONNECT: at S2 with a confirmed key, the current key, else the built-in S1 key. keys holds it:
// wipe it once the handshake's step is done
inline DashSecPassword dashConnectPassword(DashSecurityLevel configured, DashSecKeys::KeySet &keys) {
    if ((configured == DASH_SEC_ENCRYPT_AND_KEY) && (dashS2 != nullptr) && dashS2->getKeys(keys)) {
        return {(const uint8_t *)keys.primary.data(), keys.primary.size()};
    }
    return {(const uint8_t *)DASH_SEC_DEFAULT_KEY, DASH_SEC_DEFAULT_KEY_LEN};
}

// SEC TAG: checked against CONNECT's password and, at S2, the previous and pending keys (an app that hasn't fetched
// the new key yet, or one that fetched it before the server's echo reached the device)
inline bool dashVerifyTag(DashSecSession &session, DashSecurityLevel configured, const String &tag) {
    DashSecKeys::KeySet keys;
    DashSecPassword alts[2];
    size_t numAlts = 0;
    if ((configured == DASH_SEC_ENCRYPT_AND_KEY) && (dashS2 != nullptr) && dashS2->getKeys(keys)) {
        for (size_t i = 0; i < keys.numAlts; i++) {
            alts[numAlts++] = {(const uint8_t *)keys.alts[i].data(), keys.alts[i].size()};
        }
    }
    bool verified = session.verifyTag(std::string(tag.c_str()), alts, numAlts);
    keys.wipe();
    return verified;
}

#endif // ESP32
#endif
