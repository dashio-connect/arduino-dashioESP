/*
 * Ported from esp-idf-dashio: sec/include/dashio_sec_keys.hpp @ 3cec585
 * Changes: none (moved beside its .cpp).
 * Carry esp-idf-dashio changes across with extras/check_upstream.sh.
 */
/*
 * dashio_sec_keys.hpp
 *
 * S2's per-device keys, through the Dash server: a port of zephyr-dashio's src/security/dashio_sec_keys.c.
 *
 * The device makes a random key, keeps it as "pending" and sends \t<id>\tSEC\tKEY\t<key>\n on the announce topic at
 * each login to the server. Once the server has stored it, it echoes the same message on the device's control topic,
 * and the pending key becomes "current" (the old current one "previous"). A new key is made every rotationDays.
 *
 * Until a key has been confirmed the device stays at S1 (the built-in key). After that WHO reports S2, and a
 * handshake is taken with the current, previous or pending key. The key is the password in the key derivation as its
 * ASCII base64 text, exactly as sent in SEC KEY (44 bytes).
 *
 * Nothing here includes the rest of the library or ESP-IDF but the store's NVS backend (sec_keys_nvs.cpp), so
 * sec/host_test builds it alone. The time is passed in: before the clock is set (< MIN_VALID_TIME) nothing rotates.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

constexpr size_t DASH_SEC_KEY_STR_LEN = 44; // 32 random bytes, base64

// Where the keys are kept: NVS on the device (sec_keys_nvs.cpp), RAM in the host tests
class SecKeyStore {
public:
    virtual ~SecKeyStore() = default;
    virtual bool load(std::vector<uint8_t> &blob) = 0; // false if there's nothing stored
    virtual bool save(const std::vector<uint8_t> &blob) = 0;
    virtual bool erase() = 0;
};

SecKeyStore *dashSecKeysDefaultStore(); // NVS

class DashSecKeys {
public:
    static constexpr time_t MIN_VALID_TIME = 1700000000; // Before this the clock hasn't been set

    // The passwords for a handshake, in the order they're tried
    struct KeySet {
        std::string primary;
        std::string alts[2];
        size_t numAlts = 0;
        void wipe();
    };

    // The store (NVS by default; the host tests pass their own) and the rotation interval. Loads on first use
    static void init(SecKeyStore *store = nullptr, int rotationDays = 3);

    // True once the server has confirmed a key: the device is at S2
    static bool s2Active();

    // At S2: primary is the current key, the alternatives the previous and pending ones (those there are).
    // False if the device isn't at S2 yet: use the S1 key.
    static bool get(KeySet &keys);

    // Logged in to the Dash server: makes a pending key if none has been confirmed or the current one is due, and
    // returns SEC KEY for the pending key, to go on the announce topic, or "" if there's none
    static std::string onServerLogin(const std::string &deviceID, time_t now);

    // SEC KEY from the server, its echo: the pending key is promoted if it matches. True if it was
    static bool onServerKey(const std::string &key, time_t now);

    // Forget every key: back to S1 (a new Dash account)
    static bool clear();

private:
    static void load();
    static bool save();
};
