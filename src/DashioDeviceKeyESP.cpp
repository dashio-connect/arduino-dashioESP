/*
 DashioDeviceKeyESP.cpp - data kept encrypted in NVS under the device's key, ESP32. New in 1.6.0. Only linked into a
 sketch that keeps its passwords encrypted (DashioProvision::enableEncryption()) or uses S2.

 Each item is an NVS blob: a format byte, a 12-byte random nonce, the 16-byte GCM tag and the ciphertext, encrypted
 with AES-256-GCM under the device's key, with the blob's NVS key name as additional data (so one blob can't be swapped
 for another). The device's key is 32 random bytes made on first use and kept in its own namespace, "dashkey". That
 stops casual reads and a copied namespace, not a full flash dump: only flash encryption stops that.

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

#include "dashio_device_key_esp.h"
#include "sec/dashio_sec_crypto.hpp" // in the shared Dashio library
#include <mutex>
#include <vector>

namespace {

constexpr char KEY_NAMESPACE[] = "dashkey";
constexpr char KEY_NAME[] = "secrets";
constexpr uint8_t BLOB_FORMAT = 1;
constexpr size_t NONCE_LEN = 12;
constexpr size_t TAG_LEN = 16;
static_assert(DASH_SEALED_HEADER_LEN == 1 + NONCE_LEN + TAG_LEN, "the header's length");

// The device's key, read from its namespace; made and stored first if there's none and create is true
bool getDeviceKey(uint8_t key[DASH_SEC_AES256_KEY_LEN], bool create) {
    static std::mutex keyMutex; // The key is made once, though S2 saves from the MQTT task and provisioning from loop()
    std::lock_guard<std::mutex> lock(keyMutex);
    Preferences keyPrefs;
    if (!keyPrefs.begin(KEY_NAMESPACE, !create)) { // Read-only unless the key may be made: a read writes nothing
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

} // namespace

bool dashSealedSave(Preferences &prefs, const char *name, const uint8_t *data, size_t len) {
    uint8_t key[DASH_SEC_AES256_KEY_LEN];
    if (!getDeviceKey(key, true)) {
        return false;
    }
    std::vector<uint8_t> blob(DASH_SEALED_HEADER_LEN + len);
    blob[0] = BLOB_FORMAT;
    uint8_t *nonce = blob.data() + 1;
    uint8_t *tag = nonce + NONCE_LEN;
    uint8_t *cipher = tag + TAG_LEN;
    bool ok = dashSecRandom(nonce, NONCE_LEN) &&
              (dashSecAesGcmEncrypt(key, nonce, NONCE_LEN, (const uint8_t *)name, strlen(name), data, len, cipher, tag,
                                    TAG_LEN) == 0) &&
              (prefs.putBytes(name, blob.data(), blob.size()) == blob.size());
    dashSecZero(key, sizeof(key));
    return ok;
}

bool dashSealedLoad(Preferences &prefs, const char *name, uint8_t *data, size_t size, size_t &len) {
    len = 0;
    size_t blobLen = prefs.isKey(name) ? prefs.getBytesLength(name) : 0;
    if ((blobLen < DASH_SEALED_HEADER_LEN) || (blobLen - DASH_SEALED_HEADER_LEN > size)) {
        return false;
    }
    std::vector<uint8_t> blob(blobLen);
    uint8_t key[DASH_SEC_AES256_KEY_LEN];
    if ((prefs.getBytes(name, blob.data(), blobLen) != blobLen) || (blob[0] != BLOB_FORMAT) ||
        !getDeviceKey(key, false)) {
        return false;
    }
    size_t dataLen = blobLen - DASH_SEALED_HEADER_LEN;
    const uint8_t *nonce = blob.data() + 1;
    const uint8_t *tag = nonce + NONCE_LEN;
    bool ok = dashSecAesGcmDecrypt(key, nonce, NONCE_LEN, (const uint8_t *)name, strlen(name), tag, TAG_LEN,
                                   tag + TAG_LEN, dataLen, data) == 0;
    dashSecZero(key, sizeof(key));
    if (ok) {
        len = dataLen;
    } else {
        dashSecZero(data, size);
    }
    return ok;
}

#endif
