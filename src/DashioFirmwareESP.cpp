/*
 DashioFirmwareESP.cpp - Firmware updates from the Dash app (ESP32): dashEnableFirmwareUpdates().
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

#ifdef ESP32

#include "DashioESP.h"
#include "DashioControls.h"
#include "DashioDataReceiver.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_image_format.h"
#include <new>

// Only linked into a sketch that calls dashEnableFirmwareUpdates(): the connections reach it through dashData.
// The DATA protocol (chunks, hashes, retries, the lock to one connection) is Dashio's DashDataReceiver; this file
// writes the image with ESP-IDF's OTA calls and checks it as esp-idf-dashio's ota.cpp does.

extern const DashFirmwareDesc dashFirmwareDesc __attribute__((weak)); // The sketch's DASH_FIRMWARE_DESC, if it has one

namespace {

const uint16_t OTA_CHUNK_SIZE = 3000;            // Decoded bytes: the Dash server's files are stored in these (decision 65)
const int MQTT_READ_BUFFER = 4608;               // A chunk's MQTT message is about 4.1 KB (base64)
const int MQTT_WRITE_BUFFER = 2048;              // As DashioMQTT's MQTT_CLIENT_BUFFER_SIZE
const uint32_t VERIFY_MS = 30UL * 60UL * 1000UL; // A new image has this long for a working connection
const uint32_t RESTART_WAIT_MS = 2000;           // For STATUS SUCCESS to go out before the restart
const size_t DESC_OFFSET = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);

DashDataReceiver *receiver = nullptr; // Made by dashEnableFirmwareUpdates(): a global object's constructor would be linked into every sketch
esp_ota_handle_t updateHandle = 0;
const esp_partition_t *updatePartition = nullptr;

DashioDevice *device = nullptr;
#ifndef CONFIG_IDF_TARGET_ESP32H2
DashioTCP *tcp = nullptr;
DashioMQTT *mqtt = nullptr;
#endif
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
DashioBLE *ble = nullptr;
#endif

bool verifying = false;
volatile bool proved = false;
volatile ConnectionType provedBy = BLE_CONN;
uint32_t verifyStartMs = 0;
bool restartPending = false;
uint32_t restartAtMs = 0;

bool validDesc(const DashFirmwareDesc *desc) {
    return (desc != nullptr) && (desc->magic == DASH_FW_DESC_MAGIC) &&
           (memchr(desc->manuID, 0, sizeof(desc->manuID)) != nullptr) &&
           (memchr(desc->modelID, 0, sizeof(desc->modelID)) != nullptr) &&
           (memchr(desc->fwVersion, 0, sizeof(desc->fwVersion)) != nullptr) &&
           (memchr(desc->name, 0, sizeof(desc->name)) != nullptr);
}

const DashFirmwareDesc *runningDesc() {
    return validDesc(&dashFirmwareDesc) ? &dashFirmwareDesc : nullptr;
}

const char *channelName(ConnectionType type) {
    switch (type) {
    case BLE_CONN:  return "BLE";
    case TCP_CONN:  return "TCP";
    case MQTT_CONN: return "MQTT";
    default:        return "?";
    }
}

void closeUpdate() {
    if (updateHandle != 0) {
        esp_ota_abort(updateHandle);
        updateHandle = 0;
    }
}

// The first chunk holds the new image's descriptors: only the same product (manuID and modelID) and another version.
// An older version is allowed, to go back
int startOTA(const uint8_t *data, size_t len, uint32_t imageSize) {
    closeUpdate(); // One left open by a transfer that ended some other way
    updatePartition = esp_ota_get_next_update_partition(nullptr);
    if ((updatePartition == nullptr) || (updatePartition == esp_ota_get_running_partition())) { // One slot (Huge APP): it's the running one
        Serial.println(F("Firmware update: no OTA slot. Choose a partition scheme with OTA (e.g. Default or Minimal SPIFFS), not Huge APP"));
        return DASH_OTA_PARTITION_ERR;
    }
    if (imageSize > updatePartition->size) { // 0 when the app didn't send a size: then esp_ota_write fails at the end of the slot
        Serial.printf("Firmware update: the image (%u bytes) is bigger than the slot (%u bytes)\n", (unsigned)imageSize,
                      (unsigned)updatePartition->size);
        return DASH_OTA_IMAGE_TOO_BIG;
    }
    if (len < DESC_OFFSET + sizeof(DashFirmwareDesc)) {
        return DASH_OTA_BEGIN_ERR;
    }
    const DashFirmwareDesc *running = runningDesc();
    DashFirmwareDesc newDesc;
    memcpy(&newDesc, data + DESC_OFFSET, sizeof(newDesc));
    if ((running == nullptr) || !validDesc(&newDesc)) {
        Serial.println((running == nullptr) ? F("Firmware update: this sketch has no DASH_FIRMWARE_DESC")
                                            : F("Firmware update: the new firmware has no DASH_FIRMWARE_DESC"));
        return DASH_DATA_INVALID_DEVICE_TYPE_ERR;
    }
    Serial.printf("Firmware update: %s %s version %s\n", newDesc.manuID, newDesc.modelID, newDesc.fwVersion);
    if ((strcmp(newDesc.manuID, running->manuID) != 0) || (strcmp(newDesc.modelID, running->modelID) != 0)) {
        Serial.println(F("Firmware update: the new firmware is for another product"));
        return DASH_DATA_INVALID_DEVICE_TYPE_ERR;
    }
    if (strcmp(newDesc.fwVersion, running->fwVersion) == 0) {
        Serial.printf("Firmware update: version %s is already running\n", newDesc.fwVersion);
        return DASH_DATA_REVISION_ERR;
    }
    esp_err_t err = esp_ota_begin(updatePartition, OTA_WITH_SEQUENTIAL_WRITES, &updateHandle);
    if (err != ESP_OK) {
        updateHandle = 0;
        Serial.printf("Firmware update: esp_ota_begin: %s\n", esp_err_to_name(err)); // e.g. the running image isn't verified yet
        return DASH_OTA_BEGIN_ERR;
    }
    return DASH_DATA_CONTINUE;
}

int endOTA() {
    esp_err_t err = esp_ota_end(updateHandle); // Closes the update even when it fails (e.g. the image doesn't verify)
    updateHandle = 0;
    if (err != ESP_OK) {
        Serial.printf("Firmware update: esp_ota_end: %s\n", esp_err_to_name(err));
        return DASH_OTA_END_ERR;
    }
    if (esp_ota_set_boot_partition(updatePartition) != ESP_OK) {
        return DASH_OTA_END_ERR;
    }
    return DASH_DATA_FINISHED;
}

int storeOTA(const uint8_t *data, size_t len, uint16_t chunkNum, uint16_t numChunks, uint32_t totalSize) {
    if (chunkNum == 1) {
        int result = startOTA(data, len, totalSize);
        if (result != DASH_DATA_CONTINUE) {
            return result;
        }
    }
    if (updateHandle == 0) {
        return DASH_OTA_WRITE_ERR;
    }
    if (esp_ota_write(updateHandle, data, len) != ESP_OK) {
        closeUpdate();
        return DASH_OTA_WRITE_ERR;
    }
    return (chunkNum == numChunks) ? endOTA() : DASH_DATA_CONTINUE;
}

const DashDataAsset otaAsset = {"OTA", OTA_CHUNK_SIZE, true, storeOTA, closeUpdate};

void send(ConnectionType type, uint16_t handle, const String& message) {
    if (message.length() == 0) {
        return;
    }
    switch (type) {
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
    case BLE_CONN:
        if (ble != nullptr) {
            ble->sendMessage(message); // With session security, only to apps that have passed the key exchange
        }
        break;
#endif
#ifndef CONFIG_IDF_TARGET_ESP32H2
    case TCP_CONN:
        if (tcp != nullptr) {
            tcp->sendMessage(message, handle);
        }
        break;
    case MQTT_CONN:
        if (mqtt != nullptr) {
            mqtt->sendMessage(message);
        }
        break;
#endif
    default:
        break;
    }
}

void sendOutput(const DashDataOutput &out, ConnectionType senderType, uint16_t senderHandle) {
    send(senderType, senderHandle, out.toSender);
    send(receiver->ownerType(), receiver->ownerHandle(), out.toOwner);
#ifndef CONFIG_IDF_TARGET_ESP32H2
    if ((out.toServer.length() > 0) && (mqtt != nullptr)) {
        mqtt->sendMessage(out.toServer, announce_topic);
    }
#endif
    if (out.finished) {
        Serial.println(F("Firmware update: written, restarting in 2 s"));
        if (device != nullptr) {
            device->onStatusCallback(firmwareUpdated);
        }
        restartPending = true;
        restartAtMs = millis();
    }
}

void verifyTick() {
    if (!verifying) {
        return;
    }
    const DashFirmwareDesc *desc = runningDesc();
    if (proved) {
        verifying = false;
        esp_ota_mark_app_valid_cancel_rollback();
        Serial.printf("Firmware update: version %s verified over %s\n", (desc != nullptr) ? desc->fwVersion : "?",
                      channelName(provedBy));
    } else if ((millis() - verifyStartMs) > VERIFY_MS) {
        verifying = false;
        Serial.println(F("Firmware update: no connection in 30 min, going back to the previous firmware"));
        Serial.flush();
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
}

void tick() {
    verifyTick();
    if (restartPending) {
        if ((millis() - restartAtMs) > RESTART_WAIT_MS) {
            ESP.restart();
        }
        return;
    }
    DashDataOutput out;
    receiver->tick(millis(), out);
    sendOutput(out, receiver->ownerType(), receiver->ownerHandle());
}

void connectionProved(ConnectionType type) {
    if (verifying && !proved) {
        provedBy = type;
        proved = true;
    }
}

// Every message a connection receives (nullptr: from its run())
bool dataMessage(MessageData *message, void *connection) {
    if (message == nullptr) {
        tick();
        return false;
    }
    connectionProved(message->connectionType); // Any message: the connection works
    if (message->control != dataTransfer) {
        return false;
    }
    switch (message->connectionType) {
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
    case BLE_CONN:
        ble = static_cast<DashioBLE *>(connection);
        if (device == nullptr) {
            device = ble->dashioDevice;
        }
        break;
#endif
#ifndef CONFIG_IDF_TARGET_ESP32H2
    case TCP_CONN:
        tcp = static_cast<DashioTCP *>(connection);
        if (device == nullptr) {
            device = tcp->dashioDevice;
        }
        break;
    case MQTT_CONN:
        mqtt = static_cast<DashioMQTT *>(connection);
        if (device == nullptr) {
            device = mqtt->dashioDevice;
        }
        break;
#endif
    default:
        return false;
    }
    static bool begun = false;
    if (!begun) {
        const DashFirmwareDesc *desc = runningDesc();
        receiver->begin(device, &otaAsset, (desc != nullptr) ? desc->manuID : "", (desc != nullptr) ? desc->modelID : "",
                       (desc != nullptr) ? desc->fwVersion : "");
        begun = true;
    }
    verifyTick(); // A connection that just proved the image: marked valid before an update starts (esp_ota_begin refuses until then)
    if (restartPending) {
        return true;
    }
    DashDataOutput out;
    if (!receiver->handle(message, millis(), out)) {
        return false;
    }
    sendOutput(out, message->connectionType, message->connectionHandle);
    return true;
}

// What was in dashData and MessageData::dataFieldHook before these (certificates, if turned on first): passed on to
const DashDataOps *dashDataNext = nullptr;
void (*dataFieldNext)(MessageData *message, int chr) = nullptr;

bool chainedMessage(MessageData *message, void *connection) {
    return dataMessage(message, connection) || ((dashDataNext != nullptr) && dashDataNext->message(message, connection));
}

void chainedProved(ConnectionType type) {
    connectionProved(type);
    if (dashDataNext != nullptr) {
        dashDataNext->proved(type);
    }
}

void chainedField(MessageData *message, int chr) { // Each takes only its own DATA messages' fields
    DashDataReceiver::dataField(message, chr);
    if (dataFieldNext != nullptr) {
        dataFieldNext(message, chr);
    }
}

} // namespace

#ifndef CONFIG_IDF_TARGET_ESP32H2
// Before the MQTT client first starts (DashioMQTT::doBegin, on the task that owns it): arduino-mqtt allocates its
// buffers in its constructor and drops the connection on a message bigger than its read buffer, so it's built again
// with one that takes a chunk. Once: it hasn't connected yet
void DashioMQTT::dataMqttBegin(DashioMQTT *_mqtt) {
    mqtt = _mqtt;
    static bool grown = false;
    if (!grown) {
        grown = true;
        _mqtt->mqttClient.~MQTTClient();
        new (&_mqtt->mqttClient) MQTTClient(MQTT_READ_BUFFER, MQTT_WRITE_BUFFER);
    }
    if ((dashDataNext != nullptr) && (dashDataNext->mqttBegin != nullptr)) {
        dashDataNext->mqttBegin(_mqtt);
    }
}
#endif

void dashEnableFirmwareUpdates() {
#ifndef CONFIG_IDF_TARGET_ESP32H2
    static const DashDataOps ops = {chainedMessage, chainedProved, DashioMQTT::dataMqttBegin}; // Constant: no start-up code
#else
    static const DashDataOps ops = {chainedMessage, chainedProved, nullptr};
#endif
    if (receiver != nullptr) {
        return;
    }
    receiver = new DashDataReceiver();
    dashDataNext = dashData;
    dashData = &ops;
    MessageData::controlHook = dashLibraryControl;
    dataFieldNext = MessageData::dataFieldHook;
    MessageData::dataFieldHook = chainedField;
    MessageData::loadHook = MessageData::loadNow;

    const DashFirmwareDesc *desc = runningDesc();
    if (desc == nullptr) {
        Serial.println(F("DashIO: firmware updates need DASH_FIRMWARE_DESC(manuID, modelID, fwVersion, name) at file scope in the sketch (see the guide)"));
    } else {
        Serial.printf("Firmware: %s %s %s version %s\n", desc->name, desc->manuID, desc->modelID, desc->fwVersion);
    }

    // A version that rolled back may be pushed again (an update is always started by someone), so this is only printed
    const esp_partition_t *lastInvalid = esp_ota_get_last_invalid_partition();
    DashFirmwareDesc invalidDesc;
    if ((lastInvalid != nullptr) && (esp_partition_read(lastInvalid, DESC_OFFSET, &invalidDesc, sizeof(invalidDesc)) == ESP_OK) &&
        validDesc(&invalidDesc)) {
        Serial.printf("Firmware update: version %s was rolled back\n", invalidDesc.fwVersion);
    }

    // A new image waits for a working connection (DASH_FIRMWARE_DESC stopped the core marking it valid at start-up)
    esp_ota_img_states_t otaState;
    if ((esp_ota_get_state_partition(esp_ota_get_running_partition(), &otaState) == ESP_OK) &&
        (otaState == ESP_OTA_IMG_PENDING_VERIFY)) {
        verifying = true;
        proved = false;
        verifyStartMs = millis();
        Serial.println(F("Firmware update: new firmware, waiting up to 30 min for a connection"));
    }
}

#endif
