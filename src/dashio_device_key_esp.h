/*
 dashio_device_key_esp.h - DashioESP's own: data kept encrypted in NVS under the device's key, ESP32. New in 1.6.0.
 Used by DashioSecretsESP.cpp (the passwords, S4) and DashioS2ESP.cpp (S2's keys). Not for sketches.

 MIT License, Copyright (c) 2026 Craig Tuffnell, DashIO Connect Limited (see DashioESP.h)
*/

#ifndef DASHIO_DEVICE_KEY_ESP_H
#define DASHIO_DEVICE_KEY_ESP_H

#ifdef ESP32

#include <Preferences.h>

constexpr size_t DASH_SEALED_HEADER_LEN = 1 + 12 + 16; // A format byte, the nonce and the GCM tag

// Stores len bytes as the blob name in prefs (open read-write), encrypted under the device's key, which is made on
// first use. False if nothing was stored
bool dashSealedSave(Preferences &prefs, const char *name, const uint8_t *data, size_t len);

// Reads and decrypts the blob name into data (size bytes at most): its length in len. False if there's no such blob
// (data untouched) or it wouldn't decrypt (data zeroed)
bool dashSealedLoad(Preferences &prefs, const char *name, uint8_t *data, size_t size, size_t &len);

#endif // ESP32
#endif
