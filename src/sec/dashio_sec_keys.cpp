/*
 * Ported from esp-idf-dashio: sec/dashio_sec_keys.cpp @ 7e90e6d
 * Changes: wrapped in #ifndef ARDUINO_ARCH_ESP8266 (the ESP8266 build compiles every file in src/); otherwise none.
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
#ifndef ARDUINO_ARCH_ESP8266

/*
 * dashio_sec_keys.cpp
 *
 * S2's per-device keys, through the Dash server. See dashio_sec_keys.hpp and docs/security.md.
 */

#include "dashio_sec_keys.hpp"
#include "dashio_security.hpp" // dashSecRandom

#include <cstring>
#include <mutex>

#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"

namespace {

const char *TAG_KEYS = "DashSecKeys";
constexpr uint32_t KEYSTORE_VERSION = 1;
constexpr size_t KEY_RANDOM_BYTES = 32;

// Saved as one blob, so a change is made in one step
struct KeyStoreData {
    uint32_t version;
    char current[DASH_SEC_KEY_STR_LEN + 1];
    char previous[DASH_SEC_KEY_STR_LEN + 1];
    char pending[DASH_SEC_KEY_STR_LEN + 1];
    int64_t currentSince; // 0 if confirmed while the clock wasn't set
};

// Made on first use rather than at start-up: a global with a constructor stays in every application that
// links this file, even one that never calls it.
std::mutex &keysMutex() {
    static std::mutex value;
    return value;
}
KeyStoreData keystore;
bool keystoreLoaded = false;
SecKeyStore *store = nullptr;
int64_t rotationSeconds = 3 * 24 * 3600;

void zero(void *buf, size_t len) {
    mbedtls_platform_zeroize(buf, len);
}

void emptyStore() {
    zero(&keystore, sizeof(keystore));
    keystore.version = KEYSTORE_VERSION;
}

bool generateKey(char out[DASH_SEC_KEY_STR_LEN + 1]) {
    uint8_t raw[KEY_RANDOM_BYTES];
    size_t olen = 0;
    bool ok = dashSecRandom(raw, sizeof(raw)) &&
              (mbedtls_base64_encode((unsigned char *)out, DASH_SEC_KEY_STR_LEN + 1, &olen, raw, sizeof(raw)) == 0) &&
              (olen == DASH_SEC_KEY_STR_LEN);
    zero(raw, sizeof(raw));
    return ok;
}

} // namespace

void DashSecKeys::KeySet::wipe() {
    for (std::string *s : {&primary, &alts[0], &alts[1]}) {
        if (!s->empty()) {
            zero(&(*s)[0], s->size());
        }
        s->clear();
    }
    numAlts = 0;
}

void DashSecKeys::init(SecKeyStore *keyStore, int rotationDays) {
    std::lock_guard<std::mutex> lock(keysMutex());
    store = (keyStore != nullptr) ? keyStore : dashSecKeysDefaultStore();
    rotationSeconds = (int64_t)((rotationDays > 0) ? rotationDays : 1) * 24 * 3600;
    keystoreLoaded = false;
}

// Call with keysMutex held
void DashSecKeys::load() {
    if (keystoreLoaded) {
        return;
    }
    keystoreLoaded = true;
    if (store == nullptr) {
        store = dashSecKeysDefaultStore();
    }
    emptyStore();
    std::vector<uint8_t> blob;
    if ((store != nullptr) && store->load(blob)) {
        KeyStoreData loaded;
        if (blob.size() == sizeof(loaded)) {
            memcpy(&loaded, blob.data(), sizeof(loaded));
        }
        if ((blob.size() == sizeof(loaded)) && (loaded.version == KEYSTORE_VERSION)) {
            // Every string terminated, whatever was stored
            loaded.current[DASH_SEC_KEY_STR_LEN] = '\0';
            loaded.previous[DASH_SEC_KEY_STR_LEN] = '\0';
            loaded.pending[DASH_SEC_KEY_STR_LEN] = '\0';
            keystore = loaded;
        } else {
            ESP_LOGW(TAG_KEYS, "Discarding an S2 key store not understood (%u bytes)", (unsigned int)blob.size());
        }
        zero(&loaded, sizeof(loaded));
    }
    if (!blob.empty()) {
        zero(blob.data(), blob.size());
    }
}

// Call with keysMutex held
bool DashSecKeys::save() {
    std::vector<uint8_t> blob(sizeof(keystore));
    memcpy(blob.data(), &keystore, sizeof(keystore));
    bool ok = (store != nullptr) && store->save(blob);
    zero(blob.data(), blob.size());
    if (!ok) {
        ESP_LOGE(TAG_KEYS, "Can't save the S2 keys");
    }
    return ok;
}

bool DashSecKeys::s2Active() {
    std::lock_guard<std::mutex> lock(keysMutex());
    load();
    return keystore.current[0] != '\0';
}

bool DashSecKeys::get(KeySet &keys) {
    keys.wipe();
    std::lock_guard<std::mutex> lock(keysMutex());
    load();
    if (keystore.current[0] == '\0') {
        return false;
    }
    keys.primary = keystore.current;
    if (keystore.previous[0] != '\0') {
        keys.alts[keys.numAlts++] = keystore.previous;
    }
    // The server may already have the pending key, and the app have fetched it, before its echo reaches the device
    if (keystore.pending[0] != '\0') {
        keys.alts[keys.numAlts++] = keystore.pending;
    }
    return true;
}

std::string DashSecKeys::onServerLogin(const std::string &deviceID, time_t now) {
    std::lock_guard<std::mutex> lock(keysMutex());
    load();
    bool timeValid = (now >= MIN_VALID_TIME);

    if ((keystore.current[0] != '\0') && (keystore.currentSince == 0) && timeValid) {
        keystore.currentSince = now; // Confirmed before the clock was set: the interval starts now
        save();
    }

    if (keystore.pending[0] == '\0') {
        bool due = (keystore.current[0] == '\0') ||
                   (timeValid && (keystore.currentSince != 0) && ((int64_t)now - keystore.currentSince >= rotationSeconds));
        if (due) {
            if (generateKey(keystore.pending) && save()) {
                ESP_LOGI(TAG_KEYS, "New S2 key, waiting for the server to confirm it");
            } else {
                zero(keystore.pending, sizeof(keystore.pending)); // Never announce a key that wasn't saved
            }
        }
    }

    if (keystore.pending[0] == '\0') {
        return "";
    }
    std::string message = "\t";
    message += deviceID;
    message += "\tSEC\tKEY\t";
    message += keystore.pending;
    message += "\n";
    return message;
}

bool DashSecKeys::onServerKey(const std::string &key, time_t now) {
    std::lock_guard<std::mutex> lock(keysMutex());
    load();
    if ((keystore.pending[0] != '\0') && (key == keystore.pending)) {
        KeyStoreData before = keystore;
        strcpy(keystore.previous, keystore.current);
        strcpy(keystore.current, keystore.pending);
        zero(keystore.pending, sizeof(keystore.pending));
        keystore.currentSince = (now >= MIN_VALID_TIME) ? now : 0;
        bool saved = save();
        if (saved) {
            ESP_LOGI(TAG_KEYS, "S2 key confirmed by the server: now at S2");
        } else {
            keystore = before; // So it's announced again at the next login
        }
        zero(&before, sizeof(before));
        return saved;
    }
    if (key != keystore.current) {
        ESP_LOGW(TAG_KEYS, "SEC KEY from the server isn't the pending key: ignored");
    }
    return false;
}

bool DashSecKeys::clear() {
    std::lock_guard<std::mutex> lock(keysMutex());
    if (store == nullptr) {
        store = dashSecKeysDefaultStore();
    }
    emptyStore();
    keystoreLoaded = true;
    bool ok = (store != nullptr) && store->erase();
    ESP_LOGI(TAG_KEYS, "S2 keys forgotten: back to S1");
    return ok;
}

#endif // ARDUINO_ARCH_ESP8266
