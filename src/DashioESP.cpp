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

#include "DashioESP.h"
#ifdef ESP32
#include "dashio_s2_esp.h"
#endif
#ifdef ESP32
    #include <sys/time.h>
    #include "cert/isrgRootX1Pem.h"
    #define DASH_MIN_VALID_TIME 1700000000 // A CLK time earlier than this (2023-11-14) isn't used, as in esp-idf-dashio
#endif

#ifdef ESP32
    #define C64_MAX_LENGHT 1000
#endif
#ifdef ESP8266
    #define C64_MAX_LENGHT 500
#endif

const int INCOMING_BUFFER_SIZE = DashioMQTT::MIN_INCOMING_BUFFER_SIZE; // BLE's fixed size and the minimum for MQTT

// MQTT
const int MQTT_RETRY_S = 10; // Retry after 10 seconds
const int MQTT_CLIENT_BUFFER_SIZE = 2048;
const int MQTT_SEND_WAIT_MS = 1000;
const unsigned long MQTT_HANDOVER_WAIT_MS = 3000; // Longest a sendMessage() waits for room in the hand-over buffer
const unsigned int MQTT_CONFIG_QUEUE_MAX = 2;      // Layout pieces waiting for the MQTT task. Bounds the memory used
const int MQTT_SEND_BUFFER_MIN = 1024;

// BLE
const int BLE_MAX_SEND_MESSAGE_LENGTH = 256; // 185 for iPhone 6, but can be up to 517

// ---------------------------------------- WiFi ---------------------------------------

#ifndef CONFIG_IDF_TARGET_ESP32H2
bool DashioWiFi::oneSecond = false;

DashioWiFi::DashioWiFi(DashioDevice *_dashioDevice) {
    dashioDevice = _dashioDevice;
    
#ifdef ESP32
    xTaskCreatePinnedToCore(this->wifiOneSecondTask, "OneSecTask", 2048, this, 0, NULL, 0);
#endif
#ifdef ESP8266
    timer.every(1000, onTimerCallback); // 1000ms
#endif
}

#ifdef ESP32
void DashioWiFi::wifiOneSecondTask(void *parameter) {
    for(;;) {
        oneSecond = true;
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
}
#endif
#ifdef ESP8266
bool DashioWiFi::onTimerCallback(void *argument) { // Timer Interrupt
    oneSecond = true;
    return true; // to repeat the timer action - false to stop
}
#endif

void DashioWiFi::attachConnection(DashioTCP *_tcpConnection) {
    tcpConnection = _tcpConnection;
}

void DashioWiFi::detachTcp() {
    tcpConnection = nullptr;
}

void DashioWiFi::attachConnection(DashioMQTT *_mqttConnection) {
    mqttConnection = _mqttConnection;
}

void DashioWiFi::detachMqtt() {
    mqttConnection = nullptr;
}

void DashioWiFi::setOnConnectCallback(void (*connectCallback)(void)) {
    wifiConnectCallback = connectCallback;
}

void DashioWiFi::applyPowerSave() {
#ifdef ESP32
    WiFi.setSleep(powerSave); // true = minimum modem sleep (the ESP32 default), false = none
#endif
}

void DashioWiFi::reportStatus(StatusCode statusCode) {
    if (dashioDevice != nullptr) {
        dashioDevice->onStatusCallback(statusCode);
    } else if (mqttConnection != nullptr) { // TODO??? can remove in future
        mqttConnection->dashioDevice->onStatusCallback(statusCode);
    } else if (tcpConnection != nullptr) { // TODO??? can remove in future
        tcpConnection->dashioDevice->onStatusCallback(statusCode);
    }
}

void DashioWiFi::begin(char *ssid, char *password) {
#ifdef ESP32
    // Again (new WiFi details from provisioning): mDNS must end while its network interface is still there. Ended
    // after WiFi goes off, at the reconnect, it frees the gone interface and crashes the ESP32 (F25)
    if (tcpConnection != nullptr) {
        MDNS.end();
    }
#endif
    // Below is required to get WiFi to connect reliably on ESP32
    WiFi.disconnect(true);
    delay(1000);
    WiFi.mode(WIFI_STA);
    delay(1000);
    WiFi.begin(ssid, password);
    applyPowerSave();
    wifiConnectCount = 1;
}

void DashioWiFi::run() {
#ifdef ESP8266
    timer.tick();
#endif
    
    if (mqttConnection != nullptr) {
        mqttConnection->run();
    }
    
    if (tcpConnection != nullptr) {
        tcpConnection->run();
    }

    if (oneSecond) {
        oneSecond = false;

        // First, check WiFi and connect if necessary
        if (WiFi.status() != WL_CONNECTED) {
            wifiConnectCount++;
            Serial.print(F("Connecting to Wi-Fi "));
            Serial.println(String(wifiConnectCount));

            if (reported == Reported::connected) { // The connection dropped: once for each drop (F32)
                reported = Reported::disconnected;
                reportStatus(wifiDisconnected);
            }
            if (mqttConnection != nullptr) {
                mqttConnection->connectionLost(notReady);
            }

#ifdef ESP32
            // The core retries an AUTH_FAIL only once, then reports WL_CONNECT_FAILED and stops; routers give the
            // odd AUTH_FAIL to the right password, so try again every WIFI_RETRY_S instead of waiting for the restart
            // (F36). reconnect() uses the driver's settings in RAM: the stored copy may be erased (F24)
            if ((WiFi.status() == WL_CONNECT_FAILED) && (wifiConnectCount % WIFI_RETRY_S == 0)) {
                Serial.println(F("Wi-Fi connect failed, trying again"));
                WiFi.reconnect();
            }
#endif

            if ((connectTimeoutS > 0) && (wifiConnectCount > connectTimeoutS)) { // If too many fails, restart the ESP32. Sometimes ESP32's WiFi gets tied up in a knot.
                if (reported != Reported::disconnected) { // Never connected: the restart is the first the sketch hears
                    reportStatus(wifiDisconnected);
                }
                ESP.restart();
            }
        } else {
            // WiFi OK
            if (wifiConnectCount > 0) {
                wifiConnectCount = 0; // So that we only execute the following once after WiFI connection
                applyPowerSave();
                Serial.print("Connected with IP: ");
                Serial.println(WiFi.localIP());

                if (wifiConnectCallback != nullptr) { // Deprtecated
                    wifiConnectCallback();
                }

                reported = Reported::connected;
                reportStatus(wifiConnected);

                if (tcpConnection != nullptr) {
                    tcpConnection->begin();
                    tcpConnection->setupmDNSservice(macAddress());
                }
                
                if (mqttConnection != nullptr) {
                    mqttConnection->begin();
                }
            }
            if (mqttConnection != nullptr) {
#ifdef ESP32
                if (mqttConnection->esp32_mqtt_blocking) {
                    mqttConnection->checkConnection();
                }
#endif
#ifdef ESP8266
                mqttConnection->checkConnection();
#endif

            }
        }
    }
}

void DashioWiFi::end() {
    if (tcpConnection != nullptr) {
        tcpConnection->end();
    }
    
    if (mqttConnection != nullptr) {
        mqttConnection->end();
    }

    WiFi.disconnect();
}

String DashioWiFi::macAddress() {
#ifdef ESP32
  #if ESP_IDF_VERSION_MAJOR >= 5
    return Network.macAddress();
  #else
    return WiFi.macAddress();
  #endif
#endif
#ifdef ESP8266
    return WiFi.macAddress();
#endif
}

String DashioWiFi::ipAddress() {
    IPAddress ip = WiFi.localIP();
    static char ipStr[16];
    sprintf(ipStr, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
    return ipStr;
}

// --------------------------------------- Soft AP -------------------------------------

bool DashioSoftAP::begin(const String& password) {
    IPAddress IP = {192, 168, 68, 100};
    IPAddress NMask = {255, 255, 255, 0};

    Serial.println(F("Starting soft-AP"));

#ifdef ESP32
    bool result = WiFi.softAP("Dash_Provision", password.c_str(), 1, 0, 1);
#endif
#ifdef ESP8266
    bool result = WiFi.softAP(F("Dash_Provision"), password, 1, 0, 1);
#endif
    if (result == true) {
        WiFi.softAPConfig(IP, IP, NMask);

        Serial.print(F("AP IP address: "));
        Serial.println(WiFi.softAPIP());
        if (tcpConnection != nullptr) {
            originalTCPport = tcpConnection->tcpPort;
            tcpConnection->setPort(SOFT_AP_PORT);
            tcpConnection->begin();
        }
    }
    return result;
}

void DashioSoftAP::attachConnection(DashioTCP *_tcpConnection) {
    tcpConnection = _tcpConnection;
}

void DashioSoftAP::end() {
    WiFi.softAPdisconnect(false); // false = turn off soft AP
    tcpConnection->setPort(originalTCPport);
}

bool DashioSoftAP::isConnected() {
    return (WiFi.softAPgetStationNum() > 0);
}

void DashioSoftAP::run() {
    if (tcpConnection != nullptr) {
        tcpConnection->run();
    }
}

// ---------------------------------------- TCP ----------------------------------------

#ifdef ESP32
DashioTCP::DashioTCP(DashioDevice *_dashioDevice, bool _printMessages, uint16_t _tcpPort, uint8_t _maxTCPclients) {
    dashioDevice = _dashioDevice;
    tcpPort = _tcpPort;
    printMessages = _printMessages;
    wifiServer = WiFiServer(_tcpPort);

    maxTCPclients = _maxTCPclients;
    tcpClients = new TCPclient[_maxTCPclients];
}
#endif
#ifdef ESP8266
DashioTCP::DashioTCP(DashioDevice *_dashioDevice, bool _printMessages, uint16_t _tcpPort, uint8_t _maxTCPclients) : wifiServer(_tcpPort) {
    dashioDevice = _dashioDevice;
    tcpPort = _tcpPort;
    printMessages = _printMessages;

    maxTCPclients = _maxTCPclients;
    tcpClients = new TCPclient[_maxTCPclients];
}
#endif

void DashioTCP::setCallback(void (*processIncomingMessage)(MessageData *messageData)) {
    processTCPmessageCallback = processIncomingMessage;
}

void DashioTCP::setPort(uint16_t _tcpPort) {
    tcpPort = _tcpPort;
}

void DashioTCP::begin() {
#ifdef ESP32
    // Called on every Wi-Fi connect. After a Wi-Fi drop the old listening socket no longer accepts connections,
    // and begin() does nothing while the server thinks it's listening, so close it and listen again
    wifiServer.end();
#endif
    wifiServer.begin(tcpPort);
#ifdef ESP32
    if (secOps != nullptr) {
        secOps->started();
    } else {
        static bool warned = false; // Once per start: begin() runs on every WiFi connect
        dashSecurityWarning(warned, "DashIO: TCP security is off. Call tcp_con.setSecurity(DASH_SEC_ENCRYPT_ONLY) before begin() to turn it on (see the guide)");
    }
#endif
}

uint8_t DashioTCP::hasClient() {
    uint8_t rVal = 0;
    for (int i = 0; i < maxTCPclients; i++) {
        TCPclient *tcpClientPtr = &tcpClients[i];
        if (tcpClientPtr->client) {
            rVal = tcpClientPtr->client.connected();
        }
    }
    return rVal;
}

void DashioTCP::sendMessage(const String& message, uint8_t index) {
    if (index < maxTCPclients) {
        WiFiClient *clientPtr = &tcpClients[index].client;
        if (clientPtr->connected()) {
#ifdef ESP32
            if (secOps != nullptr) {
                secOps->send(this, index, message);
                return;
            }
#endif
            if (clientPtr->print(message) < message.length()) {
                // The client isn't taking data (e.g. the phone left the WiFi without closing the connection), so the write
                // timed out. Drop the client, otherwise every later send to it blocks loop() for the same timeout.
                clientPtr->stop();
                if (printMessages) {
                    Serial.println(F("TCP client dropped: write timed out"));
                }
                return;
            }
            if (printMessages) {
                Serial.println(F("---- TCP Sent ----"));
                Serial.println(message);
            }
        }
    }
}

void DashioTCP::sendMessage(const String& message) {
    for (int i = 0; i < maxTCPclients; i++) {
        sendMessage(message, i);
    }
}

void DashioTCP::setupmDNSservice(const String& id) {
    char charBuf[id.length() + 1];
    id.toCharArray(charBuf, id.length() + 1);
#ifdef ESP32
    MDNS.end(); // Called on every Wi-Fi connect: start mDNS afresh, as MDNS.begin() fails while it's already running
#endif
    if (!MDNS.begin(charBuf)) {
        if (printMessages) {
            Serial.println(F("Error starting mDNS"));
        }
        return;
    }
    if (printMessages) {
        Serial.print(F("mDNS started: "));
        Serial.println(String(tcpPort));
    }
    MDNS.addService("DashIO", "tcp", tcpPort);
}
    
void DashioTCP::end() {
    for (int i = 0; i < maxTCPclients; i++) {
        if (tcpClients[i].client) {
            tcpClients[i].client.stop();
        }
    }

#ifdef ESP8266
    MDNS.close();
#endif
    MDNS.end();
}

void DashioTCP::processConfig(uint16_t index, const String& _dashboardID) {
    sendMessage(dashioDevice->getC64ConfigBaseMessage(_dashboardID), index);
    
    int c64Length = strlen_P(dashioDevice->configC64Str);
    int length = 0;
    String message = "";
    for (int k = 0; k < c64Length; k++) {
        char myChar = pgm_read_byte_near(dashioDevice->configC64Str + k);

        message += myChar;
        length++;
        if (length == C64_MAX_LENGHT) {
            sendMessage(message, index);
            message = "";
            length = 0;
        }
    }
    message += String(END_DELIM);
    sendMessage(message, index);
}

bool DashioTCP::checkTCP(int index) {
    TCPclient *tcpClientPtr = &tcpClients[index];
    if (tcpClientPtr->client.connected()) {
#ifdef ESP32
        tcpClientPtr->data.connectionHandle = index; // Before parsing: a data chunk is checked against its sender as it comes
#endif
        while (tcpClientPtr->client.available()>0) {
            char c = tcpClientPtr->client.read();
            if (tcpClientPtr->data.processChar(c)) {
                tcpClientPtr->data.connectionHandle = index; // So we have a reference to the index in the MessageData

                if (printMessages) {
                    Serial.println(tcpClientPtr->data.getReceivedMessageForPrint(dashioDevice->getControlTypeStr(tcpClientPtr->data.control)));
                }
#ifdef ESP32
                if ((dashData != nullptr) && dashData->message(&tcpClientPtr->data, this)) {
                    continue; // A firmware update's
                }
#endif
                
                switch (tcpClientPtr->data.control) {
                case who:
                    sendMessage(dashioDevice->getWhoMessage(), index);
                    break;
                case connect:
                    sendMessage(dashioDevice->getConnectMessage(), index);
                    break;
                case config:
                    if (dashioDevice->configC64Str != nullptr) {
                        processConfig(index, tcpClientPtr->data.idStr);
                    } else {
                        if (processTCPmessageCallback != nullptr) {
                            processTCPmessageCallback(&tcpClientPtr->data);
                        }
                    }
                    break;
                default:
                    if (processTCPmessageCallback != nullptr) {
                        processTCPmessageCallback(&tcpClientPtr->data);
                    }
                    break;
                }
            }
        }
        return true;
    } else {
        return false;
    }
}

#ifdef ESP32
// The status callback's tcpConnected and tcpDisconnected, one for each app that connected or disconnected since the last
// run(). On loop(), where the sketch's code may run
void DashioTCP::reportClients() {
    uint8_t count = 0;
    for (int i = 0; i < maxTCPclients; i++) {
        if (tcpClients[i].client.connected()) {
            count++;
        }
    }
    dashioDevice->reportConnections(reportedClients, count, tcpConnected, tcpDisconnected);
}
#endif

void DashioTCP::run() {
#ifdef ESP32
    if (dashioDevice->statusCallback != nullptr) {
        reportClients();
    }
    if (dashData != nullptr) {
        dashData->message(nullptr, this); // Firmware updates: retries, timeouts, the check after an update, the restart
    }
    if (secOps != nullptr) {
        secOps->run(this);
        return;
    }
#endif
    WiFiClient newClient = wifiServer.accept();
    if (newClient) {
        bool placed = false;
        for (int i = 0; i < maxTCPclients; ++i) {
            if (!tcpClients[i].client) {
                newClient.setTimeout(2000);
                tcpClients[i].client = newClient;
                placed = true;
                break;
            }
        }
        if (!placed) {
            // Every slot is held (e.g. by the Dash app on another phone or computer), so refuse it. Say why, or the app
            // just can't connect over TCP. Not the client's address: remoteIP() costs about 600 bytes of flash in every
            // WiFi sketch, as DashioWiFi::run() links this in
            if (printMessages) {
                Serial.print(F("TCP connection refused: no free client slot (maxTCPclients "));
                Serial.print(maxTCPclients);
                Serial.println(F(")"));
            }
            newClient.stop();
        }
    }

    for (int i = 0; i < maxTCPclients; i++) {
        if (!checkTCP(i)) {
            if (tcpClients[i].client) {
                tcpClients[i].client.stop(); // This doesn't every get called
//                tcpClients[i].client = 0;
            }
        }
    }
    
#ifdef ESP8266
    MDNS.update();
#endif
}

// ---------------------------------------- MQTT ---------------------------------------

#ifdef ESP32
std::mutex DashioMQTT::mtx;
MessageData DashioMQTT::rxMessage(MQTT_CONN);
#define MQTT_LOCK std::lock_guard<std::mutex> mqttLock(mtx)
#else
#define MQTT_LOCK
#endif

// The MQTT client buffer must hold the whole PUBLISH packet: header, topic, packet ID and payload.
// A larger publish fails, and a failed publish closes the connection.
const unsigned int MQTT_MAX_PAYLOAD = MQTT_CLIENT_BUFFER_SIZE - 128;

DashioMQTT::DashioMQTT(DashioDevice *_dashioDevice, bool _sendRebootAlarm, bool _printMessages) : mqttClient(MQTT_CLIENT_BUFFER_SIZE) {
    dashioDevice = _dashioDevice;
    sendRebootAlarm  = _sendRebootAlarm;
    printMessages = _printMessages;

#ifdef ESP32
    xTaskCreatePinnedToCore(this->mqttTask, "MQTTTask", 12288, this, 1, &mqttTaskHandle, 0); // TLS handshakes need a large stack
#endif
}

DashioMQTT::DashioMQTT(DashioDevice *_dashioDevice, bool _sendRebootAlarm, bool _printMessages, int _mqttBufferSize) : mqttClient(MQTT_CLIENT_BUFFER_SIZE) {
    dashioDevice = _dashioDevice;
    sendRebootAlarm  = _sendRebootAlarm;
    printMessages = _printMessages;
    if (_mqttBufferSize >= MQTT_SEND_BUFFER_MIN) {
        mqttBuffersize = ((unsigned int)_mqttBufferSize < MQTT_MAX_PAYLOAD) ? _mqttBufferSize : MQTT_MAX_PAYLOAD;
        mqttSendBuffer.reserve(mqttBuffersize);
    }

#ifdef ESP32
    xTaskCreatePinnedToCore(this->mqttTask, "MQTTTask", 12288, this, 1, &mqttTaskHandle, 0); // TLS handshakes need a large stack
#endif
}

int DashioMQTT::incomingBufferSize = MIN_INCOMING_BUFFER_SIZE;
MessageData DashioMQTT::data(MQTT_CONN, MIN_INCOMING_BUFFER_SIZE);

bool DashioMQTT::taskMode() {
#ifdef ESP32
    return !esp32_mqtt_blocking;
#else
    return false;
#endif
}

void DashioMQTT::messageReceivedMQTTCallback(MQTTClient *client, char *topic, char *payload, int payload_length) {
    MQTT_LOCK;
    data.processMessage(String(payload)); // The message components are stored within the connection where the messageReceived flag is set
}

// Status callbacks run the sketch's code, so in task mode deliver them from run() on the loop task
void DashioMQTT::notifyStatus(StatusCode statusCode) {
#ifdef ESP32
    if (taskMode()) {
        MQTT_LOCK;
        pendingStatus.push_back(statusCode);
        return;
    }
#endif
    dashioDevice->onStatusCallback(statusCode);
}

// The connection is gone (the server or WiFi): mqttDisconnected once, if it was connected (F32). Not for end() or
// closeForSleep(), which the sketch asked for
void DashioMQTT::connectionLost(MQTTstate newState) {
    bool wasConnected;
    {
        MQTT_LOCK;
        wasConnected = (state == serverConnected) || (state == subscribed);
        state = newState;
    }
    if (wasConnected) {
        notifyStatus(mqttDisconnected); // Outside the lock: in task mode it takes it
    }
}

void DashioMQTT::checkAndSendMQTTbuffer() {
    if (mqttSendBuffer.length() > 0) {
        unsigned long timeNow = millis();
        long timeSinceLastMessage = timeNow - lastSentMessageTime;
        if (timeSinceLastMessage < 0) {timeSinceLastMessage = MQTT_SEND_WAIT_MS;}
        if (timeSinceLastMessage >= MQTT_SEND_WAIT_MS) {
            lastSentMessageTime = timeNow;
            publishMessage(mqttSendBuffer, data_topic);
            mqttSendBuffer.clear();
        }
    }
}

// Not task mode: publish the batched data now, without the batching wait
void DashioMQTT::flushSendBuffer() {
    if (mqttSendBuffer.length() > 0) {
        lastSentMessageTime = millis();
        publishMessage(mqttSendBuffer, data_topic);
        mqttSendBuffer.clear();
    }
}

bool DashioMQTT::publishMessage(const String& message, MQTTTopicType topic) {
    if (!mqttClient.connected()) {
        return false;
    }
    String publishTopic = dashioDevice->getMQTTTopic(username, topic);
    bool sent = mqttClient.publish(publishTopic.c_str(), message.c_str(), false, dataQoS);

    if (printMessages) {
        Serial.print(sent ? F("---- MQTT Sent ---- Topic: ") : F("---- MQTT publish failed ---- Topic: "));
        Serial.println(publishTopic);
        Serial.println(message);
    }
    return sent;
}

void DashioMQTT::sendMessage(const String& message, MQTTTopicType topic) {
    if ((topic == alarm_topic) && holdAlarm(message)) {
        return;
    }
#ifdef ESP32
    if (taskMode()) {
        if ((topic != data_topic) && (xTaskGetCurrentTaskHandle() == mqttTaskHandle)) {
            publishMessage(message, topic); // Already in the MQTT task (e.g. onConnected), so publish directly
            return;
        }
        if (topic >= will_topic) {
            return;
        }
        // Hand over to the MQTT task. A burst of messages (e.g. the layout) can be bigger than the hand-over buffer, so when
        // a message doesn't fit, wait for the MQTT task to publish what is already waiting rather than dropping the message.
        // It is dropped only if it can never fit, if this is the MQTT task itself (it can't publish while it waits), if
        // MQTT is not connected (nothing is being published) or if the wait times out.
        unsigned long waitStart = millis();
        for (;;) {
            {
                MQTT_LOCK;
                String& buffer = (topic == data_topic) ? mqttSendBuffer : pendingTopicBuffer[topic];
                unsigned int maxLen = ((topic == data_topic) && (mqttBuffersize > 0)) ? mqttBuffersize : MQTT_MAX_PAYLOAD;
                if (buffer.length() + message.length() <= maxLen) {
                    buffer += message;
                    return;
                }
                if (buffer.length() == 0) {
                    return; // Larger than the whole buffer, so it can never fit
                }
            }
            if ((xTaskGetCurrentTaskHandle() == mqttTaskHandle) || (state != subscribed) || (millis() - waitStart > MQTT_HANDOVER_WAIT_MS)) {
                return;
            }
            delay(5);
        }
    }
#endif
    if (mqttBuffersize >= MQTT_SEND_BUFFER_MIN && topic == data_topic) {
        // A message that doesn't fit isn't dropped: what is already waiting is published first, and a message bigger
        // than the whole buffer is published on its own
        if (mqttSendBuffer.length() + message.length() > (unsigned int)mqttBuffersize) {
            flushSendBuffer();
            if (message.length() > (unsigned int)mqttBuffersize) {
                lastSentMessageTime = millis();
                publishMessage(message, data_topic);
                return;
            }
        }
        mqttSendBuffer += message;
        checkAndSendMQTTbuffer();
    } else if (!publishMessage(message, topic) && (topic == alarm_topic)) {
        // Blocking: just after WiFi drops, the client can still say it's connected (ESP8266), so the publish is what
        // fails. Held as if the connection had been seen to go
        MQTT_LOCK;
        keepAlarm(message);
    }
}

void DashioMQTT::sendAlarmMessage(const String& message) {
    sendMessage(message, alarm_topic);
}

// An alarm (sendAlarmMessage() or sendMessage(message, alarm_topic)) while the server isn't connected: held (the oldest
// dropped once ALARM_HOLD_MAX are held) and sent after ONLINE and WHO at the next login; returns true. Once connected
// (serverConnected, before onConnected()) it returns false and the alarm is sent as before: in task mode it waits in the
// hand-over buffer, published after onConnected()'s messages
bool DashioMQTT::holdAlarm(const String& message) {
    MQTT_LOCK;
    bool connected = (state == serverConnected) || (state == subscribed);
    if (connected && !taskMode()) { // Blocking: a dropped connection isn't in state until the next run()
        connected = mqttClient.connected();
    }
    if (connected) {
        return false;
    }
    keepAlarm(message);
    return true;
}

void DashioMQTT::keepAlarm(const String& message) {
    if (heldAlarmCount == ALARM_HOLD_MAX) {
        const char *end = strchr(heldAlarms.c_str(), '\n'); // The oldest (all, for a sketch's message with no \n)
        heldAlarms.remove(0, (end == nullptr) ? heldAlarms.length() : (end - heldAlarms.c_str()) + 1);
        heldAlarmCount--;
    }
    heldAlarms += message;
    heldAlarmCount++;
    alarmWaiting = true;
}

// From onConnected(), after ONLINE and WHO: one publish, as the hand-over buffer sends alarms in task mode
void DashioMQTT::sendHeldAlarms() {
    String held((char *)0);
    {
        MQTT_LOCK;
        held = std::move(heldAlarms);
        heldAlarms = String();
        heldAlarmCount = 0;
        alarmWaiting = false;
    }
    if (held.length() > 0) {
        sendMessage(held, alarm_topic);
    }
}

void DashioMQTT::sendWhoAnnounce() {
    sendMessage(dashioDevice->getWhoMessage(), announce_topic);
}

#ifdef ESP32
// Queue a piece of the layout for the MQTT task, which publishes it ahead of all other messages and without the batching
// wait. A piece that fits with the one before it shares its publish. If two pieces are already waiting, wait for the task
// to publish one. A piece is dropped only if it can never be published, if this is the MQTT task itself (it can't publish
// while it waits), if MQTT is not connected or if the wait times out.
void DashioMQTT::queueConfig(const String& piece) {
    if (piece.length() > MQTT_MAX_PAYLOAD) {
        return;
    }
    unsigned long waitStart = millis();
    for (;;) {
        {
            MQTT_LOCK;
            if (!configQueue.empty() && (configQueue.back().length() + piece.length() <= MQTT_MAX_PAYLOAD)) {
                configQueue.back() += piece;
                return;
            }
            if (configQueue.size() < MQTT_CONFIG_QUEUE_MAX) {
                configQueue.push_back(piece);
                return;
            }
        }
        if ((xTaskGetCurrentTaskHandle() == mqttTaskHandle) || (state != subscribed) || (millis() - waitStart > MQTT_HANDOVER_WAIT_MS)) {
            return;
        }
        delay(5);
    }
}
#endif

void DashioMQTT::sendConfigPiece(const String& piece) {
#ifdef ESP32
    if (taskMode()) {
        queueConfig(piece);
        return;
    }
#endif
    // Not batched: anything already waiting goes first so the order is kept, then the piece goes out straight away
    flushSendBuffer();
    publishMessage(piece, data_topic);
}

void DashioMQTT::processConfig(const String& _dashboardID) {
#ifdef ESP32
    configActive = true; // Other data waits, so nothing can end up in the middle of the layout
#endif
    String message = dashioDevice->getC64ConfigBaseMessage(_dashboardID); // The header goes out in the first piece

    int c64Length = strlen_P(dashioDevice->configC64Str);
    int length = 0;
    for (int k = 0; k < c64Length; k++) {
        char myChar = pgm_read_byte_near(dashioDevice->configC64Str + k);

        message += myChar;
        length++;
        if (length == (MQTT_CLIENT_BUFFER_SIZE / 2)) {
            sendConfigPiece(message);
            message = "";
            length = 0;
        }
    }
    message += String(END_DELIM);
    sendConfigPiece(message);
#ifdef ESP32
    configActive = false;
#endif
}

void DashioMQTT::addDashStore(ControlType controlType, String controlID) {
    DashStore tempDashStore[dashStoreSize];
    
    if (dashStore != nullptr) {
        for (int i=0; i<dashStoreSize; i++) {
            tempDashStore[i] = dashStore[i];
        }
        delete[] dashStore;
    }

    dashStore = new DashStore[dashStoreSize + 1];
    for (int i=0; i<dashStoreSize; i++) {
        dashStore[i] = tempDashStore[i];
    }
    DashStore newDashStore = {controlType, controlID};
    dashStore[dashStoreSize] = newDashStore;
    dashStoreSize += 1;
}

void DashioMQTT::setupLWT() {
    // Setup MQTT Last Will and Testament message (Optional). Keep alive time is keepAliveS (default 60s)

    String willTopic = dashioDevice->getMQTTTopic(username, will_topic);
    String offlineMessage = dashioDevice->getOfflineMessage();
    mqttClient.setWill(willTopic.c_str(), offlineMessage.c_str(), false, dataQoS);

    if (printMessages) {
        Serial.print(F("LWT topic: "));
        Serial.println(willTopic);
        
        Serial.print(F("LWT message: "));
        Serial.println(offlineMessage);
    }
}

void DashioMQTT::setCallback(void (*processIncomingMessage)(MessageData *messageData)) {
    processMQTTmessageCallback = processIncomingMessage;
}
    
#ifdef ESP32
void DashioMQTT::enableCertCheck() {
    // Here, not in begin(), so a sketch that doesn't call this doesn't link setCACert() or the certificate.
    // The client keeps it across connections; it also clears an earlier setInsecure()
    wifiClient.setCACert(ISRG_ROOT_X1_PEM);
    certCheck = true;
}

void DashioMQTT::enableServerClock() {
    serverClock = &handleServerClock; // The only reference to it, so a sketch that doesn't call this doesn't carry it
}

// With no message: asks the Dash server for the time (it replies with CLK). With a CLK message,
// "\t<deviceID>\tCLK\t<reqID>\t<unix time>\n" (UTC seconds), sets the clock, as esp-idf-dashio's DashComms::setClock() does
void DashioMQTT::handleServerClock(DashioMQTT *mqtt, MessageData *message) {
    if (message == nullptr) {
        mqtt->sendMessage(mqtt->dashioDevice->getClockMessage(), announce_topic);
        return;
    }
    long long unixTime = 0;
    bool valid = (message->payloadStr.length() > 0);
    if (valid) {
        char *end = nullptr;
        unixTime = strtoll(message->payloadStr.c_str(), &end, 10);
        valid = (*end == '\0') && (unixTime >= DASH_MIN_VALID_TIME);
    }
    if (!valid) {
        if (mqtt->printMessages) {
            Serial.print(F("Invalid CLK time: "));
            Serial.println(message->payloadStr);
        }
        return;
    }
    struct timeval tv = {}; // tv_usec must be 0: settimeofday() adds it unchecked
    tv.tv_sec = (time_t)unixTime;
    settimeofday(&tv, NULL);
    mqtt->notifyStatus(clockSet);
}
#endif

void DashioMQTT::setup(char *_username, char *_password) {
    username = _username;
    password = _password;
    state = notReady;
}

void DashioMQTT::begin() {
#ifdef ESP32
    if (taskMode()) {
        beginRequested = true; // The MQTT task owns mqttClient, so it does the work
        return;
    }
#endif
    doBegin();
}

void DashioMQTT::doBegin() {
    if (incomingBufferSize < MIN_INCOMING_BUFFER_SIZE) {
        incomingBufferSize = MIN_INCOMING_BUFFER_SIZE;
    }
    {
        MQTT_LOCK;
        data.setBufferSize(incomingBufferSize); // If the allocation fails the previous buffer stays in use
    }
    bool insecure = wifiSetInsecure;
#ifdef ESP32
    insecure = insecure && !certCheck; // enableCertCheck() wins: wifiClient already has the CA
#endif
    if (insecure) {
        wifiClient.setInsecure();
#ifdef ESP32
        static bool warned = false; // Once per start: begin() runs on every WiFi connect
        dashSecurityWarning(warned, "DashIO: the MQTT server's certificate isn't checked. Call mqtt_con.enableCertCheck() to check it (see the guide)");
#endif
    }
#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32H2)
    if ((certOps == nullptr) && (strcmp(mqttHost, DASH_SERVER) == 0)) {
        static bool warnedCert = false;
        dashSecurityWarning(warnedCert, "DashIO: the Dash server login uses your password. Call mqtt_con.enableCertificates(dashProvision) to log in with a certificate instead (see the guide)");
    }
#endif

#ifdef ESP32
    if (dashData != nullptr) {
        dashData->mqttBegin(this); // Firmware updates: a receive buffer that takes a chunk
    }
#endif
    mqttClient.onMessageAdvanced(messageReceivedMQTTCallback);
    mqttClient.setOptions(keepAliveS, true, mqttTimeoutMs);  // keep alive, clean session, timeout
    mqttClient.begin(mqttHost, mqttPort, wifiClient);
  
    setupLWT(); // Once the deviceID is known
    if (mqttConnectCount > 0) { // A count left from before WiFi dropped would hold the login back up to 10 s and raise
        mqttConnectCount = 0;   // a stray mqttDisconnected. A negative count is the certificate's backoff: kept
    }
    state = disconnected;
}

void DashioMQTT::onConnected() {
    // Subscribe to private MQTT connection
    String subscriberTopic = dashioDevice->getMQTTSubscribeTopic(username);
    mqttClient.subscribe(subscriberTopic.c_str(), controlQoS); // ... and subscribe

    // Send MQTT ONLINE and WHO messages to connection (Optional)
    // WHO is only required here if using the Dash server and it must be send to the ANNOUNCE topic
    if (enableOnOffline) {
        sendMessage(dashioDevice->getOnlineMessage());
    }
    sendMessage(dashioDevice->getWhoMessage(), announce_topic); // Update announce topic with new name
#ifdef ESP32
    if (dashS2 != nullptr) { // S2: a new or unconfirmed key goes to the server, which echoes it once stored
        dashS2->login(this);
    }
    if (dashData != nullptr) {
        dashData->proved(MQTT_CONN); // Logged in to the server: new firmware is kept
    }
    if (serverClock != nullptr) {
        serverClock(this, nullptr); // Ask for the time: the clock isn't battery backed
    }
#endif
    
    if (dashStore != nullptr) {
        for (int i=0; i<dashStoreSize; i++) { // Announce control for data store on dash server
            sendMessage(dashioDevice->getDataStoreEnableMessage(dashStore[i]), announce_topic);
        }
    }
    
    if (reboot) {
        reboot = false;
        if (sendRebootAlarm) {
/*
            esp_reset_reason_t reason = esp_reset_reason();
            String reasonStr = "Reboot: ";
            switch (reason) {
                case ESP_RST_POWERON:
                    reasonStr += "POWER";
                    break;
                case ESP_RST_BROWNOUT:
                    reasonStr += "BROWNOUT";
                    break;
                case ESP_RST_SW:
                    reasonStr += "SOFTWARE";
                    break;
                case ESP_RST_PANIC:
                    reasonStr += "PANIC";
                    break;
                case ESP_RST_EXT:
                    reasonStr += "EXTERNAL";
                    break;
                case ESP_RST_PWR_GLITCH:
                    reasonStr += "POWER GLITCH";
                    break;
                case ESP_RST_CPU_LOCKUP:
                    reasonStr += "CPU LOCKUP";
                    break;
                case ESP_RST_WDT:
                    reasonStr += "WATCHDOG";
                    break;
                case ESP_RST_TASK_WDT:
                    reasonStr += "TASK WATCHDOG";
                    break;
                default:
                    reasonStr += String(reason);
            }

// ESP_RST_INT_WDT,    //!< Reset (software or hardware) due to interrupt watchdog
// ESP_RST_DEEPSLEEP,  //!< Reset after exiting deep sleep mode
// ESP_RST_SDIO,       //!< Reset over SDIO
// ESP_RST_USB,        //!< Reset by USB peripheral
// ESP_RST_JTAG,       //!< Reset by JTAG
// ESP_RST_EFUSE,      //!< Reset due to efuse error
// ESP_RST_CPU_LOCKUP, //!< Reset due to CPU lock up (double exception)

            sendAlarmMessage(dashioDevice->getAlarmMessage("ALX", reasonStr, dashioDevice->name));
*/
            sendAlarmMessage(dashioDevice->getAlarmMessage("ALX", "System Reboot", dashioDevice->name));
        }
    }
    sendHeldAlarms();
    
    notifyStatus(mqttConnected);
}

void DashioMQTT::hostConnect() {
    Serial.print(F("Connecting MQTT..."));
    state = connecting;

/* In case deviceID.c_str() gives trouble
    int idLen = dashioDevice->deviceID.length() + 1;
    char clientID[idLen];
    dashioDevice->deviceID.toCharArray(clientID, idLen);
*/
    const char *clientID = dashioDevice->deviceID.c_str();
    const char *user = username;
    const char *pass = password;
#ifdef ESP32
    if (certOps != nullptr) { // Certificates: the certificate on 8885 (clientID d-<deviceID>, no login), or the password
        certOps->connecting(this, clientID, user, pass);
    }
#endif
    bool connected = mqttClient.connect(clientID, user, pass, false); // skip = false is the default. Used in order to establish and verify TLS connections manually before giving control to the MQTT client
#ifdef ESP32
    if (certOps != nullptr) {
        certOps->connected(this, connected);
    }
#endif
    if (connected) {
        if (printMessages) {
            Serial.println(F("connected"));
        }
        state = serverConnected;
    } else {
        if (printMessages) {
            Serial.print(F("failed - Try again in 10 seconds. E = "));
            Serial.println(String(mqttClient.lastError()) + "  R = " + mqttClient.returnCode());
            // Invalid URL or port => E = -3  R = 0
            // Invalid username or password => E = -10  R = 5
            // Invalid SSL record => E = -5  R = 6
        }
#ifdef ESP32
        // A refused CONNACK (not the server being unavailable): only new login details fix it
        int returnCode = mqttClient.returnCode();
        if ((mqttClient.lastError() == LWMQTT_CONNECTION_DENIED) && (returnCode != LWMQTT_SERVER_UNAVAILABLE)) {
            notifyStatus(mqttLoginRefused);
        }
#endif
        state = disconnected;
    }
}

void DashioMQTT::checkConnection() {
    // Check and connect MQTT as necessary
#ifdef ESP32
    if (certOps != nullptr) {
        certOps->tick(this); // Once a second, on the task that owns mqttClient
    }
#endif
    if (WiFi.status() == WL_CONNECTED) {
        if (state == disconnected) {
            // An alarm is held: try now. Not when the count is 0 (a try is due anyway) or 1 (one has just failed), nor
            // while it's negative (the certificate's backoff)
            if (alarmWaiting && (mqttConnectCount > 1)) {
                alarmWaiting = false;
                mqttConnectCount = 0;
            }
            if (mqttConnectCount == 0) {
                hostConnect();
            }
            if (mqttConnectCount >= MQTT_RETRY_S) {
                mqttConnectCount = 0;

                notifyStatus(mqttDisconnected);
            } else {
                mqttConnectCount++;
            }
        } else if (state == serverConnected) {
            mqttConnectCount = 0;
        }
    }
}
    
#ifdef ESP32
// Task mode: the only place mqttClient is used, so slow publishes and reconnects never block loop()
void DashioMQTT::mqttTask(void * parameter) {
    DashioMQTT *mqttConn = (DashioMQTT *) parameter;
    unsigned long lastCheck = 0;
    for(;;) {
        if ((mqttConn != nullptr) && mqttConn->taskMode()) {
            mqttConn->service();
            if (millis() - lastCheck >= 1000) { // Once a second, as DashioWiFi::run() does when blocking
                lastCheck = millis();
                mqttConn->checkConnection();
            }
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

void DashioMQTT::service() {
    if (beginRequested) {
        beginRequested = false;
        doBegin();
    }
    if (endRequested) {
        endRequested = false;
        doEnd();
    }

    if (mqttClient.connected()) {
        mqttClient.loop();

        if (state == serverConnected) {
            onConnected();
            state = subscribed;
        }
        sendPending();
    } else if ((state == serverConnected) || (state == subscribed)) {
        connectionLost(disconnected);
    }
}

// Publish whatever other tasks have handed over. Data is batched no more often than MQTT_SEND_WAIT_MS
// when a batching buffer size was given, as in checkAndSendMQTTbuffer().
void DashioMQTT::sendPending() {
    // The layout has priority over everything else on the data topic: publish its pieces first, straight away
    for (;;) {
        String piece((char *)0);
        {
            MQTT_LOCK;
            if (configQueue.empty()) {
                break;
            }
            piece = configQueue.front();
            configQueue.pop_front();
        }
        publishMessage(piece, data_topic);
    }

    for (int t = 0; t < will_topic; t++) {
        MQTTTopicType topic = (MQTTTopicType)t;
        String message((char *)0);
        {
            MQTT_LOCK;
            if ((topic == data_topic) && configActive) {
                continue; // A layout is still being queued, so nothing may be published in the middle of it
            }
            String& buffer = (topic == data_topic) ? mqttSendBuffer : pendingTopicBuffer[t];
            if (buffer.length() == 0) {
                continue;
            }
            if ((topic == data_topic) && (mqttBuffersize > 0) && (millis() - lastSentMessageTime < (unsigned long)MQTT_SEND_WAIT_MS)) {
                continue;
            }
            message = buffer;
            buffer.clear();
        }
        if (topic == data_topic) {
            lastSentMessageTime = millis();
        }
        publishMessage(message, topic);
    }
}

// Copy the parsed message out under the lock so the client callback can parse the next one into data
bool DashioMQTT::takeMessage() {
    MQTT_LOCK;
    if (!data.messageReceived) {
        data.checkBuffer();
    }
    if (!data.messageReceived) {
        return false;
    }
    rxMessage.connectionType = data.connectionType;
    rxMessage.checkPrefix = data.checkPrefix;
    rxMessage.deviceID = data.deviceID;
    rxMessage.control = data.control;
    rxMessage.idStr = data.idStr;
    rxMessage.payloadStr = data.payloadStr;
    rxMessage.payloadStr2 = data.payloadStr2;
    rxMessage.connectionHandle = data.connectionHandle;
    rxMessage.messageReceived = true;
    data.messageReceived = false;
    data.checkBuffer(); // Start on the next buffered message
    return true;
}

void DashioMQTT::dispatchStatus() {
    for (;;) {
        StatusCode statusCode;
        {
            MQTT_LOCK;
            if (pendingStatus.empty()) {
                return;
            }
            statusCode = pendingStatus.front();
            pendingStatus.pop_front();
        }
        dashioDevice->onStatusCallback(statusCode);
    }
}
#endif

void DashioMQTT::handleMessage(MessageData *message) {
#ifdef ESP32
    if (dashS2 != nullptr) { // S2: SEC KEY, the server's echo of the device's key, is taken and the key wiped first
        dashS2->mqttMessage(this, message);
    }
#endif
    if (printMessages) {
        Serial.println(message->getReceivedMessageForPrint(dashioDevice->getControlTypeStr(message->control)));
    }
#ifdef ESP32
    if ((layoutUpload != nullptr) && layoutUpload(this, message)) {
        return; // CFG DASH, or the server's reply to a piece of the layout
    }
    if ((dashData != nullptr) && dashData->message(message, this)) {
        return; // A firmware update's
    }
#endif

    switch (message->control) {
        case who:
            sendMessage(dashioDevice->getWhoMessage());
            break;
        case connect:
            sendMessage(dashioDevice->getConnectMessage());
            break;
        case config:
            if (dashioDevice->configC64Str != nullptr) {
                if (message->idStr == DASH_SERVER_ID) {
                    sendServerConfig();
                } else {
                    processConfig(message->idStr);
                }
            } else {
                if (processMQTTmessageCallback != nullptr) {
                    processMQTTmessageCallback(message);
                }
            }
            break;
#ifdef ESP32
        case dashClock:
            if (serverClock != nullptr) {
                serverClock(this, message);
            }
            if (processMQTTmessageCallback != nullptr) { // As before, so a sketch's own clock code still runs
                processMQTTmessageCallback(message);
            }
            break;
#endif
        default:
            if (processMQTTmessageCallback != nullptr) {
                processMQTTmessageCallback(message);
            }
            break;
    }
}

// The dash server asks a store and forward device for its layout with the ID DASH, so phones can load it while the device
// is offline (dashio-connect/dash#52). The reply is the one a phone gets, but in one publish on the announce topic, where
// the server reads it. A layout too big for one publish isn't sent, and the server asks again on the next connect.
void DashioMQTT::sendServerConfig() {
    String header = dashioDevice->getC64ConfigBaseMessage(DASH_SERVER_ID);
    size_t c64Length = strlen_P(dashioDevice->configC64Str);
    size_t length = header.length() + c64Length + 1;
    if (length > MQTT_MAX_PAYLOAD) {
#ifdef ESP32
        Serial.printf("Layout is %u bytes, over the %u bytes that can be sent to the Dash server: not sent. Call mqtt_con.enableLayoutUpload() to send it in pieces (see the guide)\n",
                      (unsigned)c64Length, (unsigned)(MQTT_MAX_PAYLOAD - header.length() - 1));
#else
        Serial.printf("Layout is %u bytes, over the %u bytes that can be sent to the Dash server: not sent\n",
                      (unsigned)c64Length, (unsigned)(MQTT_MAX_PAYLOAD - header.length() - 1));
#endif
        return;
    }
    String message((char *)0);
    message.reserve(length); // Exactly the reply's size, freed once it's handed over
    message += header;
    for (size_t k = 0; k < c64Length; k++) {
        message += (char)pgm_read_byte_near(dashioDevice->configC64Str + k);
    }
    message += String(END_DELIM);
    sendMessage(message, announce_topic);
}

void DashioMQTT::run() {
#ifdef ESP32
    if (dashData != nullptr) {
        dashData->message(nullptr, this);
    }
    if (layoutUpload != nullptr) {
        layoutUpload(this, nullptr); // A piece of the layout sent again if the server hasn't replied
    }
    if (taskMode()) { // The MQTT task does the network work; here only handle incoming messages and status
        dispatchStatus();
        if (takeMessage()) {
            handleMessage(&rxMessage);
        }
        return;
    }
#endif
    if (mqttClient.connected()) {
        mqttClient.loop();

        if (state == serverConnected) {
            onConnected();
            state = subscribed;
        }

        if (data.messageReceived) {
            data.messageReceived = false;
            handleMessage(&data);
        }

        data.checkBuffer();
        checkAndSendMQTTbuffer();
    } else if ((state == serverConnected) || (state == subscribed)) {
        connectionLost(disconnected);
    }
}

void DashioMQTT::end() {
#ifdef ESP32
    if (taskMode()) {
        endRequested = true; // The MQTT task owns mqttClient, so it does the work
        return;
    }
#endif
    doEnd();
}

void DashioMQTT::doEnd() {
    // Publish everything still waiting, which would otherwise be lost when the connection closes
#ifdef ESP32
    if (taskMode()) { // Runs in the MQTT task, so it can publish what other tasks have handed over
        sendPending(); // Layout pieces and the other topics
        String waiting((char *)0);
        {
            MQTT_LOCK;
            waiting = mqttSendBuffer; // Data sendPending() left for the batching wait
            mqttSendBuffer.clear();
        }
        if (waiting.length() > 0) {
            lastSentMessageTime = millis();
            publishMessage(waiting, data_topic);
        }
    } else
#endif
    {
        flushSendBuffer(); // Batched data
    }
    if (enableOnOffline) {
        publishMessage(dashioDevice->getOfflineMessage(), data_topic); // Directly, as the connection is about to close
    }
    mqttClient.disconnect();
}

#ifdef ESP8266
void DashioMQTT::setTLSSession(BearSSL::Session *session) {
    wifiClient.setSession(session);
}

void DashioMQTT::closeForSleep() {
    flushSendBuffer();
    wifiClient.stop(); // The ESP8266 core saves the TLS session here
    state = disconnected;
}

void DashioMQTT::setTLSBufferSizes(int recvBytes, int xmitBytes) {
    wifiClient.setBufferSizes(recvBytes, xmitBytes); // The buffers are allocated when the connection opens
}
#endif
#endif

#ifdef ESP32
const DashS2Ops *dashS2 = nullptr; // S2: set by dashEnableS2() (DashioS2ESP.cpp)
const DashDataOps *dashData = nullptr; // Firmware updates and certificates: set by dashEnableFirmwareUpdates() (DashioFirmwareESP.cpp) and enableCertificates() (DashioCertESP.cpp)

void dashSecurityWarning(bool &warned, const char *text) {
    if (!warned && DashioDevice::securityWarnings) {
        warned = true;
        Serial.println(text);
    }
}

static const char *s2HintCall = nullptr; // dashSetS2Hint()

void dashSetS2Hint(const char *call) {
    s2HintCall = call;
}

void dashS2Warning(bool &warned, const char *connection, const char *call) {
    if (!warned && DashioDevice::securityWarnings) {
        warned = true;
        Serial.printf("DashIO: %s uses the built-in key (S1). Call %s for a key of its own from the Dash server (S2, see the guide)\n",
                      connection, (s2HintCall != nullptr) ? s2HintCall : call);
    }
}
#endif

// ---------------------------------------- BLE ----------------------------------------
#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S2)

bool DashioBLE::printMessages = false;
MessageData DashioBLE::data(BLE_CONN, INCOMING_BUFFER_SIZE);
MessageData DashioBLE::rxMessage(BLE_CONN);

// data is written by the BLE host task and checkConnectionTask (under mtx) and read by run() on the
// loop task. Copy the parsed message out under the lock before clearing messageReceived, otherwise
// checkBuffer() can parse the next message into data's Strings while run() is still using them.
// Like DashioMQTT::takeMessage(), the buffer is drained here, so loop() gets each buffered message straight away
// instead of waiting for the next BLE write or the 100 ms checkConnectionTask (messages backed up and were lost).
bool DashioBLE::takeMessage() {
    std::lock_guard<std::mutex> lck(mtx);
    if (!data.messageReceived) {
        data.checkBuffer();
    }
    if (!data.messageReceived) {
        return false;
    }
    rxMessage.connectionType = data.connectionType;
    rxMessage.checkPrefix = data.checkPrefix;
    rxMessage.deviceID = data.deviceID;
    rxMessage.control = data.control;
    rxMessage.idStr = data.idStr;
    rxMessage.payloadStr = data.payloadStr;
    rxMessage.payloadStr2 = data.payloadStr2;
    rxMessage.connectionHandle = data.connectionHandle;
    rxMessage.messageReceived = true;
    data.messageReceived = false;
    data.checkBuffer(); // Start on the next buffered message
    return true;
}

std::mutex DashioBLE::mtx;

// Whether BLE advertises: false while BLE Button Enable holds BLE off (DashioBLEButtonESP.cpp). Every place that
// starts advertising checks it (dashioBLEgap.c too)
extern "C" {
volatile bool dash_ble_advertising = true;
}

#if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
NimBLEServer *DashioBLE::pServer = nullptr;
NimBLECharacteristic *DashioBLE::pCharacteristic = nullptr;
NimBLEAdvertising *DashioBLE::pAdvertising = nullptr;
uint8_t DashioBLE::maxBLEclients = 1;
uint32_t DashioBLE::passKey = 0;
uint8_t DashioBLE::advNotActiveCount = 0;
BLEclientHolder *DashioBLE::bleClients = nullptr;

DashioBLE::DashioBLE(DashioDevice *_dashioDevice, bool _printMessages) {
    dashioDevice = _dashioDevice;
    printMessages = _printMessages;
    maxBLEclients = 1;
    
    initialiseClientHolders();
    xTaskCreatePinnedToCore(this->checkConnectionTask, "CheckBLEconnTask", 4096, this, 0, NULL, 0);
}

DashioBLE::DashioBLE(DashioDevice *_dashioDevice, bool _printMessages, uint8_t _maxBLEclients) {
    dashioDevice = _dashioDevice;
    printMessages = _printMessages;
    maxBLEclients = _maxBLEclients;
    
    initialiseClientHolders();
    xTaskCreatePinnedToCore(this->checkConnectionTask, "CheckBLEconnTask", 4096, this, 0, NULL, 0);
}

void DashioBLE::setCallback(void (*processIncomingMessage)(MessageData *messageData)) {
    processBLEmessageCallback = processIncomingMessage;
}

class ServerCallbacks: public NimBLEServerCallbacks {
public:
    ServerCallbacks(DashioBLE * local_DashioBLE): local_DashioBLE(local_DashioBLE) { }
    DashioBLE *local_DashioBLE = nullptr;

    void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) {
        ESP_LOGI(DTAG, "BLE Client Connected, handle: %d", connInfo.getConnHandle());
        if (!local_DashioBLE->setConnectionActive(connInfo.getConnHandle())) {
            ESP_LOGI(DTAG, "No connections left for handle: %d", connInfo.getConnHandle());
        }

        if (dash_ble_advertising && (pServer->getConnectedCount() < local_DashioBLE->maxBLEclients)) {
            NimBLEDevice::startAdvertising(); // Keep advertising for more connections
        }
    }
    
    void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) {
        ESP_LOGI(DTAG, "BLE Client Disconnected, handle: %d, reason: %d", connInfo.getConnHandle(), reason);
        local_DashioBLE->setConnectionInactive(connInfo.getConnHandle());
        if (dash_ble_advertising) {
            NimBLEDevice::startAdvertising(); // Restart advertising for more connections
        }
    }

    // Security callback functions
    void onPassKeyEntry(NimBLEConnInfo& connInfo) { // Not used
        ESP_LOGI(DTAG,"Server Passkey Request: %d", local_DashioBLE->passKey);
        NimBLEDevice::injectPassKey(connInfo, local_DashioBLE->passKey);
    }

    void onConfirmPasskey(NimBLEConnInfo& connInfo, uint32_t pass_key) { // Not used
        ESP_LOGI(DTAG, "The passkey number: %d", pass_key);
        NimBLEDevice::injectConfirmPasskey(connInfo, local_DashioBLE->passKey == pass_key);
    }

    void onAuthenticationComplete(NimBLEConnInfo& connInfo) {
        if (connInfo.isAuthenticated()) {
            ESP_LOGI(DTAG, "BLE Authenticated");
        } else {
            ESP_LOGI(DTAG, "BLE Authentication FAIL");
            local_DashioBLE->setConnectionAuthState(connInfo.getConnHandle(), BLE_AUTH_FAIL);
        }
        if (connInfo.isEncrypted()) {
            ESP_LOGI(DTAG, "BLE Encrypted");
        }
        if (connInfo.isBonded()) {
            ESP_LOGI(DTAG, "BLE Bonded");
            local_DashioBLE->setConnectionAuthState(connInfo.getConnHandle(), BLE_AUTH_REQ_CONN);
        }
    }
};

class CharacteristicCallbacks: public NimBLECharacteristicCallbacks {
public:
    CharacteristicCallbacks(DashioBLE * local_DashioBLE): local_DashioBLE(local_DashioBLE) { }
    DashioBLE *local_DashioBLE = nullptr;
    
    void onWrite(NimBLECharacteristic *pCharacteristic, NimBLEConnInfo& connInfo) { // BLE callback for when a message is received
        std::string bleStr = pCharacteristic->getValue();
        if (bleStr.length() > 0) {
            String bleMessage = String(bleStr.c_str());
            std::lock_guard<std::mutex> lck(local_DashioBLE->mtx);
            local_DashioBLE->data.processMessage(bleMessage, connInfo.getConnHandle()); /// The message components are stored within the connection where the messageReceived flag is set
            local_DashioBLE->data.checkBuffer(); /// Forces the message to be processed. If only a half message, then it gets it underway and the handle is managed correctly
        }
    }

    void onStatus(NimBLECharacteristic* pCharacteristic, int code) {
        if (code == 0) {
            local_DashioBLE->notificationComplete = true;
        }
    }
};

void DashioBLE::bleNotifyValue(const String& message) {
    uint16_t count = 0;
    while (!notificationComplete) {
        vTaskDelay(5 / portTICK_PERIOD_MS);
        count++;
        if (count >= 100) {
            notificationComplete = true; // emergency exit
        }
    }
    notificationComplete = false;

    if (printMessages) {
        Serial.println(message);
    }
    pCharacteristic->setValue(message);
    pCharacteristic->notify();
}

void DashioBLE::sendMessage(const String& message) {
    if (secOps != nullptr) {
        secOps->broadcast(this, message);
        return;
    }
    sendMessage(message, false);
}

void DashioBLE::sendMessage(const String& message, bool cfgOverride) {
    if (isConnected() && (!isConfig || cfgOverride)) {
        if (printMessages) {
            Serial.println(F("---- BLE Sent ----"));
        }

        int maxMessageLength = NimBLEDevice::getMTU() - 3;
        
        if (message.length() <= maxMessageLength) {
            bleNotifyValue(message);
        } else {
            int messageLength = message.length();
            int numFullStrings = messageLength / maxMessageLength;
    
            String subStr((char *)0);
            subStr.reserve(maxMessageLength);
            
            int start = 0;
            for (unsigned int i = 0; i < numFullStrings; i++) {
                subStr = message.substring(start, start + maxMessageLength);
                bleNotifyValue(subStr);
                start += maxMessageLength;
            }
            if (start < messageLength) {
                subStr = message.substring(start);
                bleNotifyValue(subStr);
            }
        }
    }
}

void DashioBLE::processConfig(const String& _dashboardID) {
    isConfig = true;
    notificationComplete = true;

    sendMessage(dashioDevice->getC64ConfigBaseMessage(_dashboardID), true);

    int maxMessageLength = NimBLEDevice::getMTU() - 3;
    int c64Length = strlen_P(dashioDevice->configC64Str);
    int length = 0;
    String message = "";
    for (int k = 0; k < c64Length; k++) {
        char myChar = pgm_read_byte_near(dashioDevice->configC64Str + k);

        message += myChar;
        length++;
        if (length == maxMessageLength) {
            sendMessage(message, true);
            message = "";
            length = 0;
            vTaskDelay(100 / portTICK_PERIOD_MS); // Or will send messages too quicky
        }
    }
    message += String(END_DELIM);
    sendMessage(message, true);
    isConfig = false;
}

void DashioBLE::run() {
    if (dashioDevice->statusCallback != nullptr) {
        reportClients();
    }
    if (dashData != nullptr) {
        dashData->message(nullptr, this); // Firmware updates: retries, timeouts, the check after an update, the restart
    }
    if (buttonHook != nullptr) {
        buttonHook(this); // BLE Button Enable: the button and the time BLE stays on
    }
    if (secureBLE && (bleClients != nullptr)) {
        for (int i = 0; i < maxBLEclients; i++) {
            if (bleClients[i].authState == BLE_AUTH_REQ_CONN) {
                bleClients[i].authState = BLE_AUTHENTICATED;
                sendMessage(dashioDevice->getConnectMessage()); /// This will go to all BLE clients as Arduino NimBLE doesn't yet allow messagein individual clients
                break; // Remove break when NimBLE can send to specific client/connectionHandle
            }
        }
    }
    
    if (takeMessage()) {
        if (secOps != nullptr) {
            secOps->handle(this, &rxMessage, false);
            return;
        }
        if (printMessages) {
            Serial.println(rxMessage.getReceivedMessageForPrint(dashioDevice->getControlTypeStr(rxMessage.control)));
        }
        if ((dashData != nullptr) && dashData->message(&rxMessage, this)) {
            return; // A firmware update's (every message also shows the connection works)
        }
        
        bool startAuth = false;
        
        switch (rxMessage.control) {
            case who:
                sendMessage(dashioDevice->getWhoMessage());
                break;
            case connect:
                if (secureBLE && (bleClients != nullptr)) {
                    for (int i = 0; i < maxBLEclients; i++) {
                        if (bleClients[i].connectionHandle == rxMessage.connectionHandle) {
                            if (bleClients[i].authState == BLE_NOT_AUTH) {
                                startAuth = true;
                            }
                        }
                    }
                }
                if (startAuth) {
                    NimBLEDevice::startSecurity(rxMessage.connectionHandle);
                } else {
                    sendMessage(dashioDevice->getConnectMessage());
                }
                break;
            case config:
                if (dashioDevice->configC64Str != nullptr) {
                    processConfig(rxMessage.idStr);
                } else {
                    if (processBLEmessageCallback != nullptr) {
                        processBLEmessageCallback(&rxMessage);
                    }
                }
                break;
            default:
                if (processBLEmessageCallback != nullptr) {
                    processBLEmessageCallback(&rxMessage);
                }
                break;
        }
    }
}

void DashioBLE::checkConnectionTask(void * parameter) {
    for(;;) {
        // Monitor advertising, because sometimes it stops
        if (NimBLEDevice::getServer() != nullptr) {
            NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
            if (adv != nullptr) {
                if (!adv->isAdvertising() && dash_ble_advertising) {
                    if (pServer->getConnectedCount() < maxBLEclients) {
                        advNotActiveCount++;
                        if (advNotActiveCount >= 10) { // 1 second
                            advNotActiveCount = 0;
                            adv->start();
                        }
                    }
                }
            }
        }

        {
            std::lock_guard<std::mutex> lck(mtx); // Scoped so the lock is released before the delay
            data.checkBuffer(); // Not really necessary, but just in case.
        }
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
}

void DashioBLE::end() {
    NimBLEDevice::deinit(true);
}

void DashBLE::setPassKey(uint32_t _passKey) {
    passKey = _passKey;
    secureBLE = (String(passKey).length() == 6);
    
    // Setup BLE security (optional)
    if (secureBLE) {
        NimBLEDevice::setSecurityAuth(true, true, false); // bool bonding, bool mitm (man in the middle), bool sc
        NimBLEDevice::setSecurityPasskey(passKey);
        NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY); // uint8_t iocap Sets the Input/Output capabilities of this device.
    }
}
        
void DashioBLE::begin(uint32_t _passKey) {
    std::string localName = "DashIO_";
    localName += std::string(dashioDevice->type.c_str());
    NimBLEDevice::init(localName);
    NimBLEDevice::setMTU(BLE_MAX_SEND_MESSAGE_LENGTH);
    
    if ((String(_passKey).length() == 6)) {
        setPassKey(_passKey);
    } else if ((String(passKey).length() == 6)) {
        setPassKey(passKey); // in case passKey was set BEFORE NimBLEDevice::init
    }

    // Setup server, service and characteristic
    pServer = NimBLEDevice::createServer();
    pServer->setCallbacks(new ServerCallbacks(this));
    NimBLEService *pService = pServer->createService(SERVICE_UUID);
    pCharacteristic = pService->createCharacteristic(CHARACTERISTIC_UUID, NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::NOTIFY);
    pCharacteristic->setCallbacks(new CharacteristicCallbacks(this));
    pService->start();
    
    // Setup BLE advertising
    pAdvertising = NimBLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->enableScanResponse(true);
    pAdvertising->setName(localName);
    pAdvertising->setPreferredParams(0x06,0x12);
    if (dash_ble_advertising) {
        pAdvertising->start();
    }
    if (secOps != nullptr) {
        secOps->started();
    } else {
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: BLE security is off. Call ble_con.setSecurity(DASH_SEC_ENCRYPT_ONLY) before begin() to turn it on (see the guide)");
    }
}
    
String DashioBLE::macAddress() {
    BLEAddress bdAddr = NimBLEDevice::getAddress();
    return bdAddr.toString().c_str();
}

void DashioBLE::advertise() {
    if (dash_ble_advertising) {
        pAdvertising->start();
    }
}

void DashioBLE::setAdvertising(bool on) {
    dash_ble_advertising = on;
    if (pAdvertising == nullptr) {
        return; // Before begin(), which starts it or not
    }
    if (on) {
        pAdvertising->start();
    } else {
        NimBLEDevice::stopAdvertising();
    }
}

void DashioBLE::disconnectAll() {
    if (pServer != nullptr) {
        for (uint16_t connHandle : pServer->getPeerDevices()) {
            pServer->disconnect(connHandle);
        }
    }
}

bool DashioBLE::isConnected() {
    if (pServer != nullptr) {
        return (pServer->getConnectedCount() > 0);
    } else {
        return false;
    }
}

void DashioBLE::initialiseClientHolders() {
    if (bleClients == nullptr) {
        bleClients = new BLEclientHolder[maxBLEclients];
    }
}

bool DashioBLE::setConnectionActive(uint16_t conn_handle) {
    bool success = false;
    if (bleClients != nullptr) {
        for (int i = 0; i < maxBLEclients; i++) { // Just incase it already exists
            if (bleClients[i].connectionHandle == conn_handle) {
                bleClients[i].active = true;
                success = true;
                break;
            }
        }

        if (!success) { // Find an inactive con holder and use it
            for (int i = 0; i < maxBLEclients; i++) {
                if (bleClients[i].active == false) {
                    bleClients[i].connectionHandle = conn_handle;
                    bleClients[i].active = true;
                    success = true;
                    break;
                }
            }
        }
    }
    return success;
}

void DashioBLE::setConnectionInactive(uint16_t conn_handle) {
    if (bleClients != nullptr) {
        for (int i = 0; i < maxBLEclients; i++) {
            if (bleClients[i].connectionHandle == conn_handle) {
                bleClients[i].connectionHandle = -1;
                bleClients[i].active = false;
                bleClients[i].authState = BLE_NOT_AUTH;
            }
        }
    }
}

void DashioBLE::setConnectionAuthState(uint16_t conn_handle, BLEauthState authState) {
    if (bleClients != nullptr) {
        for (int i = 0; i < maxBLEclients; i++) {
            if (bleClients[i].connectionHandle == conn_handle) {
                bleClients[i].authState = authState;
            }
        }
    }
}
#else
DashioBLE::DashioBLE(DashioDevice *_dashioDevice, bool _printMessages) {
    dash_log_sync_with_esp32(); // So DASH_LOGE works

    dashioDevice = _dashioDevice;
    printMessages = _printMessages;
    maxBLEclients = 1;
    
    char localName[64];  // adjust size as needed
    strcpy(localName, "DashIO_");
    strcat(localName, dashioDevice->type.c_str());
    ble_init(&messageReceivedCallback, localName);

    initialiseClientHolders();
    xTaskCreatePinnedToCore(this->checkConnectionTask, "CheckBLEconnTask", 4096, this, 0, NULL, 0);
}

DashioBLE::DashioBLE(DashioDevice *_dashioDevice, bool _printMessages, uint8_t _maxBLEclients) {
    dash_log_sync_with_esp32(); // So DASH_LOGE works

    dashioDevice = _dashioDevice;
    printMessages = _printMessages;
    maxBLEclients = _maxBLEclients;
    
    char localName[64];  // adjust size as needed
    strcpy(localName, "DashIO_");
    strcat(localName, dashioDevice->type.c_str());
    ble_init(&messageReceivedCallback, localName);

    initialiseClientHolders();
    xTaskCreatePinnedToCore(this->checkConnectionTask, "CheckBLEconnTask", 4096, this, 0, NULL, 0);
}

void DashioBLE::sendMessage(BLEclientHolder *connection, const String& message, bool cfgOverride) {
    if ((connection != NULL) && (!isConfig || cfgOverride)) {
        uint16_t maxMessageLength = connection->mtu - 3;

        if (message.length() <= maxMessageLength) {
            bleNotifyValue(connection->connectionHandle, message.c_str(), message.length());
        } else {
            int messageLength = message.length();
            int numFullStrings = messageLength / maxMessageLength;

            String subStr((char *)0);
            subStr.reserve(maxMessageLength);

            // A piece that can't be sent (no NimBLE buffers) ends the message there: cut short rather than with a hole
            // in it. The next message's leading tab restarts the receiver's parser (as esp-idf-dashio does)
            int start = 0;
            for (unsigned int i = 0; i < numFullStrings; i++) {
                subStr = message.substring(start, start + maxMessageLength); // substring() takes the end, not a length
                if (!bleNotifyValue(connection->connectionHandle, subStr.c_str(), subStr.length())) {
                    start = messageLength;
                    break;
                }
                start += maxMessageLength;
            }
            if (start < messageLength) {
                subStr = message.substring(start);
                bleNotifyValue(connection->connectionHandle, subStr.c_str(), subStr.length());
            }
        }
    }

    if (printMessages && (connection != NULL)) { // NULL if the client disconnected before its message was processed
        ESP_LOGI(DTAG, "---- BLE Sent ---- ConnHndle: %d", connection->connectionHandle);
        ESP_LOGI(DTAG, "%s\n", message.c_str());
    }
}

void DashioBLE::sendMessage(const String& message) {
    if (secOps != nullptr) {
        secOps->broadcast(this, message);
        return;
    }
    if (bleClients != NULL) {
        for (int i = 0; i < maxBLEclients; i++) {
            BLEclientHolder connectionHolder = bleClients[i];
            if (connectionHolder.active) {
                sendMessage(&connectionHolder, message, false);
            }
        }
    }
}

void DashioBLE::processConfig(BLEclientHolder *connection, const String& _dashboardID) {
    if (connection == NULL) { // Client disconnected before its CONFIG request was processed
        return;
    }
    isConfig = true;

    sendMessage(connection, dashioDevice->getC64ConfigBaseMessage(_dashboardID), true);

    uint16_t maxMessageLength = connection->mtu - 3;
    int c64Length = strlen_P(dashioDevice->configC64Str);
    int length = 0;
    String message = "";
    for (int k = 0; k < c64Length; k++) {
        char myChar = pgm_read_byte_near(dashioDevice->configC64Str + k);

        message += myChar;
        length++;
        if (length == maxMessageLength) {
            sendMessage(connection, message, true);
            message = "";
            length = 0;
            vTaskDelay(100 / portTICK_PERIOD_MS); // Or will send messages too quicky
        }
    }
    message += String(END_DELIM);
    sendMessage(connection, message, true);
    isConfig = false;
}

void DashioBLE::run() {
    if (dashioDevice->statusCallback != nullptr) {
        reportClients();
    }
    if (dashData != nullptr) {
        dashData->message(nullptr, this); // Firmware updates: retries, timeouts, the check after an update, the restart
    }
    if (buttonHook != nullptr) {
        buttonHook(this); // BLE Button Enable: the button and the time BLE stays on
    }
    if (secureBLE && (bleClients != nullptr)) {
        for (int i = 0; i < maxBLEclients; i++) {
            if (bleClients[i].authState == BLE_AUTH_REQ_CONN) {
                bleClients[i].authState = BLE_AUTHENTICATED;
                sendMessage(dashioDevice->getConnectMessage()); /// This will go to all BLE clients as Arduino NimBLE doesn't yet allow messagein individual clients
                break; // Remove break when NimBLE can send to specific client/connectionHandle
            }
        }
    }

    if (takeMessage()) {
        if (secOps != nullptr) {
            secOps->handle(this, &rxMessage, false);
            return;
        }
        struct BLEclientHolder *connection = getConnection(rxMessage.connectionHandle);
        
        if (printMessages) {
            Serial.println(rxMessage.getReceivedMessageForPrint(dashioDevice->getControlTypeStr(rxMessage.control)));
        }
        if ((dashData != nullptr) && dashData->message(&rxMessage, this)) {
            return; // A firmware update's (every message also shows the connection works)
        }
        
        switch (rxMessage.control) {
            case who:
                sendMessage(connection, dashioDevice->getWhoMessage(), false);
                break;
            case connect: {
                    bool startAuth = false;
                    if (secureBLE && (bleClients != nullptr)) {
                        for (int i = 0; i < maxBLEclients; i++) {
                            if (bleClients[i].connectionHandle == rxMessage.connectionHandle) {
                                if (bleClients[i].authState == BLE_NOT_AUTH) {
                                    startAuth = true;
                                }
                            }
                        }
                    }
                    if (startAuth) {
                        ble_start_security(rxMessage.connectionHandle);
                    } else {
                        sendMessage(connection, dashioDevice->getConnectMessage(), false);
                    }
                }
                break;
            case config:
                if (dashioDevice->configC64Str != nullptr) {
                    processConfig(connection, rxMessage.idStr);
                } else {
                    if (processBLEmessageCallback != nullptr) {
                        processBLEmessageCallback(&rxMessage);
                    }
                }
                break;
            default:
                if (processBLEmessageCallback != nullptr) {
                    processBLEmessageCallback(&rxMessage);
                }
                break;
        }
    }
}

void DashioBLE::checkConnectionTask(void * parameter) {
    for(;;) {
        {
            std::lock_guard<std::mutex> lck(mtx); // Scoped so the lock is released before the delay
            data.checkBuffer(); // Not really necessary, but just in case.
        }
        vTaskDelay(100 / portTICK_PERIOD_MS);
    }
}

void DashioBLE::end() {
    ble_stop();
}

void DashioBLE::setCallback(void (*processIncomingMessage)(MessageData *messageData)) {
    processBLEmessageCallback = processIncomingMessage;
}

void DashioBLE::messageReceivedCallback(uint16_t conn_handle, char *message, uint16_t length) {
    if (length > 0) {
        String bleMessage = String(message, length);
        std::lock_guard<std::mutex> lck(mtx);
        data.processMessage(bleMessage, conn_handle); /// The message components are stored within the connection where the messageReceived flag is set
        data.checkBuffer(); /// Forces the message to be processed. If only a half message, then it gets it underway and the handle is managed correctly
    }
}

void DashBLE::setPassKey(uint32_t _passKey) {
    ble_secure(_passKey);
    secureBLE = (String(_passKey).length() == 6);
}
        
void DashioBLE::begin(uint32_t _passKey) {
    if ((String(_passKey).length() == 6)) { // Don't remove passKey if it has been previously set
        setPassKey(_passKey);
    }

    ble_begin();
    if (secOps != nullptr) {
        secOps->started();
    } else {
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: BLE security is off. Call ble_con.setSecurity(DASH_SEC_ENCRYPT_ONLY) before begin() to turn it on (see the guide)");
    }
}
    
String DashioBLE::macAddress() {
    ble_addr_t addr;
    uint8_t addr_val[6];
    uint8_t addr_type;

    // Get the identity address type and value
    int rc = ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr_val, NULL);
    if (rc != 0) {
        // If there is no public address, use the random one
        rc = ble_hs_id_copy_addr(BLE_ADDR_RANDOM, addr_val, NULL);
    }

    if (rc == 0) {
        char addr_str[18];
        sprintf(addr_str, "%02X:%02X:%02X:%02X:%02X:%02X",
                addr_val[5], addr_val[4], addr_val[3],
                addr_val[2], addr_val[1], addr_val[0]);

        return addr_str;
    } else {
        ESP_LOGE(DTAG, "Failed to get BLE address");
        return "";
    }
}

void DashioBLE::advertise() {
    ble_advertise(); // Checks dash_ble_advertising
}

void DashioBLE::setAdvertising(bool on) {
    dash_ble_advertising = on;
    if (on) {
        ble_advertise();
    } else {
        ble_gap_adv_stop();
    }
}

void DashioBLE::disconnectAll() {
    for (int i = 0; i < maxBLEclients; i++) {
        if (bleClients[i].active) {
            ble_gap_terminate(bleClients[i].connectionHandle, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
}

bool DashioBLE::isConnected() {
    for (int i = 0; i < maxBLEclients; i++) {
        if (bleClients[i].active == true) {
            return true;
        }
    }
    return false;
}

void DashioBLE::initialiseClientHolders() {
    if (bleClients == nullptr) {
        bleClients = new BLEclientHolder[maxBLEclients];
    }
}

#endif

// The status callback's bleConnected and bleDisconnected, one for each phone that connected or disconnected since the
// last run(). On loop(), as the BLE stack's callbacks run in its own task
void DashioBLE::reportClients() {
    uint8_t count = 0;
    if (bleClients != nullptr) {
        for (int i = 0; i < maxBLEclients; i++) {
            if (bleClients[i].active) {
                count++;
            }
        }
    }
    dashioDevice->reportConnections(reportedClients, count, bleConnected, bleDisconnected);
}

#endif
// -------------------------------------------------------------------------------------

#endif
