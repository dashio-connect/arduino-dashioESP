/*
 DashioESP.h - Library for BLE, TCP & dash MQTT connectivity for ESP32 & ESP8266
 development boards.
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

#ifndef DashioESP_h
#define DashioESP_h

//#define USE_NIMBLE

#include "Arduino.h"

#include <WiFiClientSecure.h>  // Included in the espressif library
#include <MQTT.h>              // arduino-mqtt library created by Joël Gähwiler.

#ifdef ESP8266
    #include <arduino-timer.h>
    #include <ESP8266WiFi.h>   // Included in the 8266 Arduino library
    #include <ESP8266mDNS.h>   // Included in the 8266 Arduino library
#endif

#ifdef ESP32
    #include <deque>
    #include <mutex>
    #include <WiFi.h>
    #include <esp_wifi.h>

    #ifndef CONFIG_IDF_TARGET_ESP32S2
        #if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
            #include <NimBLEDevice.h>  // ESP32 BLE Arduino library by Neil Kolban. Included in Arduino IDE
        #else
            #include "dashioBLEgap.h"
        #endif
    #endif
    #include <ESPmDNS.h>       // Included in the espressif library
#endif

#include "Dashio.h"

#define SOFT_AP_PORT 55892

// Bluetooth Light (BLE)
// Create 128 bit UUIDs with a tool such as https://www.uuidgenerator.net/
#define SERVICE_UUID        "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CHARACTERISTIC_UUID "beb5483e-36e1-4688-b7f5-ea07361b26a8"

// MQTT
#define DATA_QOS 1
#define CONTROL_QOS 2
#define MQTT_KEEP_ALIVE_S 60   // Broker drops the connection after 1.5 x this with no packets, so it must outlast the longest blocking publish (up to MQTT_TIMEOUT_MS)
#define MQTT_TIMEOUT_MS 25000  // Max wait for PUBACK/CONNACK. A timeout closes the connection, so don't set this below typical broker ack latency
#define WIFI_RETRY_S 10        // ESP32: a failed WiFi connect (e.g. a stray AUTH_FAIL) is tried again this often (F36)

#ifdef ESP32
// S2, per-device keys through the Dash server (dashio_s2_esp.h, DashioS2ESP.cpp): set by dashEnableS2() when BLE or TCP
// is set to S2, so a sketch without S2 carries none of it
struct DashS2Ops;
extern const DashS2Ops *dashS2;
void dashEnableS2();

// Security warnings (decision 16): text printed straight to Serial (F8), once (warned), unless
// dashDevice.setSecurityWarnings(false). Text only: a warning references no feature code
void dashSecurityWarning(bool &warned, const char *text);
// S2 recommended when BLE or TCP has S1 only (decision 16): "<BLE|TCP> uses the built-in key (S1). Call <call> for a key
// of its own...". call is the connection's own setSecurity() unless a library set its own with dashSetS2Hint() (F35)
void dashS2Warning(bool &warned, const char *connection, const char *call);
// New in 1.5.0. For a library built on DashioESP that turns S2 on its own way, e.g. "enableS2() before begin()" for
// DashioCommsESP. The text is kept, not copied: pass a string literal
void dashSetS2Hint(const char *call);

// New in 1.5.0. On a board with PSRAM (turned on in Tools > PSRAM): mbedTLS (the TLS connection to the Dash server,
// its buffers and handshake, about 40 KB at the login) and every allocation of 512 bytes or more go to PSRAM first,
// and to internal RAM when PSRAM is full. Internal RAM is what BLE, WiFi and the tasks need, and what runs out first:
// on an ESP32-S3 with BLE, TCP and MQTT it raises the lowest free internal RAM at the login from about 35 KB to 88 KB.
// Call first in setup(), before anything starts: memory taken before the call stays where it is. Returns false, and
// changes nothing, without PSRAM (on the ESP32-C3, C6 and H2, or with PSRAM disabled). The rest of the sketch's
// allocations of 512 bytes or more go to PSRAM too, so keep buffers that need internal RAM (DMA, for example) on
// heap_caps_malloc() with MALLOC_CAP_INTERNAL or MALLOC_CAP_DMA. See the guide
bool dashUsePSRAM();

// New in 1.5.0. Firmware updates from the Dash app: the app pushes new firmware over BLE, TCP or MQTT, or has the
// device fetch it from the Dash server. Needs DASH_FIRMWARE_DESC at file scope and dashEnableFirmwareUpdates() in
// setup(), before the connections' begin(). See the guide
struct DashFirmwareDesc { // As esp-idf-dashio's: straight after esp_app_desc_t, at offset 288 of the .bin
    uint32_t magic;
    char manuID[16];
    char modelID[32];
    char fwVersion[32];
    char name[32];
};
#define DASH_FW_DESC_MAGIC 0x44415348 // "DASH"

// The firmware's identity, for the Dash app and server: manufacturer ID, model ID, version (change it for each
// release) and product name. A new version is only taken for the same manufacturer and model. It also stops the
// core marking new firmware as good at start-up: dashEnableFirmwareUpdates() marks it once a connection works,
// within 30 minutes, or goes back to the previous firmware. So a sketch with it must call dashEnableFirmwareUpdates()
// The core's hook (esp32-hal-misc.c, C). Declared here so the prototype the Arduino IDE writes for a function it finds
// in a .ino keeps C linkage
extern "C" bool verifyRollbackLater();
#define DASH_FIRMWARE_DESC(_manuID, _modelID, _fwVersion, _name) \
    extern const DashFirmwareDesc dashFirmwareDesc; \
    const __attribute__((section(".rodata_custom_desc"))) DashFirmwareDesc dashFirmwareDesc = {DASH_FW_DESC_MAGIC, _manuID, _modelID, _fwVersion, _name}; \
    extern "C" bool verifyRollbackLater() { return true; }

// Set by dashEnableFirmwareUpdates() (DashioFirmwareESP.cpp) and DashioMQTT::enableCertificates() (DashioCertESP.cpp),
// so a sketch without either carries none of it
class DashioMQTT;
struct DashDataOps {
    // Every received message (it shows the connection works, so new firmware is kept): true if the library took it
    // (DATA). nullptr, from each connection's run(): retries, timeouts, the check after an update, the restart
    bool (*message)(MessageData *message, void *connection);
    void (*proved)(ConnectionType type); // A connection works without a message: an MQTT login, a BLE key exchange
    void (*mqttBegin)(DashioMQTT *mqtt); // Before the MQTT client first starts
};
// The features that take DATA messages (firmware updates, certificates) each put their ops here and pass on to the
// ops that were here before (dashDataNext in each), so either can be turned on first
extern const DashDataOps *dashData;
void dashEnableFirmwareUpdates();

class DashioProvision;
// Set by DashioMQTT::enableCertificates() (DashioCertESP.cpp), all called on the task that owns the MQTT client
struct DashCertOps {
    // Before each connect: the TLS client, host and port for the login, and its client ID, username and password
    void (*connecting)(DashioMQTT *mqtt, const char *&clientID, const char *&user, const char *&pass);
    void (*connected)(DashioMQTT *mqtt, bool ok); // After each connect: whether it worked
    void (*tick)(DashioMQTT *mqtt);               // Once a second
};
#endif

// ---------------------------------------- TCP ----------------------------------------

#ifndef CONFIG_IDF_TARGET_ESP32H2
#ifdef ESP32
class DashioTCP;
// TCP session security (S3): set by DashioTCP::setSecurity() (DashioTCP_sec_ESP.cpp), so a sketch that doesn't call
// it carries none of it
struct DashTcpSecOps {
    void (*run)(DashioTCP *tcp);                                    // run(): new clients, received messages
    void (*send)(DashioTCP *tcp, int index, const String& message); // Encrypted once the client is authenticated
    void (*started)();                                              // begin(): recommends S2 when only S3 is on
};
#endif

struct TCPclient {
    WiFiClient client;
    MessageData data = MessageData(TCP_CONN);
};

class DashioTCP {
private:
    WiFiServer wifiServer;
    TCPclient *tcpClients = nullptr;
    uint8_t maxTCPclients = 1;

    bool checkTCP(int index);
    void (*processTCPmessageCallback)(MessageData *messageData) = nullptr;
    void processConfig(uint16_t index, const String& _dashboardID);
#ifdef ESP32
    // TCP session security (setSecurity()): with it on, run() is secOps->run and every send goes to secOps->send.
    // All of it is in DashioTCP_sec_ESP.cpp
    const DashTcpSecOps *secOps = nullptr;
    static void secRun(DashioTCP *tcp);
    static void secSend(DashioTCP *tcp, int index, const String& message);
    void secHandle(int index, MessageData *message);
    void secHandleMessage(int index, MessageData *message);
    bool secSendRaw(int index, const char *data, size_t len);
    void secDropClient(int index);
    uint8_t reportedClients = 0; // Connected apps last reported to the status callback (tcpConnected, tcpDisconnected)
    void reportClients();
#endif

public:
    DashioDevice *dashioDevice = nullptr;
    bool printMessages = false;
    uint16_t tcpPort = 5650;
    uint8_t hasClient();

    DashioTCP(DashioDevice *_dashioDevice, bool _printMessages = false, uint16_t _tcpPort = 5650, uint8_t _maxTCPclients = 1);
    void setCallback(void (*processIncomingMessage)(MessageData *messageData));
    void setPort(uint16_t _tcpPort);
    void begin();
    void sendMessage(const String& message, uint8_t index);
    void sendMessage(const String& message);
    void setupmDNSservice(const String& id);
    void startupServer();
    void run();
    
    void end();
#ifdef ESP32
    // New in 1.5.0. TCP session security (S3 on TCP): the Dash app and the device agree a key for each connection,
    // as BLE's S1 does, and every message after that is encrypted, both ways. Before it, only WHO is answered. Call
    // before WiFi connects with DASH_SEC_ENCRYPT_ONLY, or DASH_SEC_ENCRYPT_AND_KEY for S2: the same, with a key for
    // this device from the Dash server instead of the built-in one, so only apps on the owner's account (or one shared
    // with it) can connect. S2 needs MQTT to the Dash server, and stays at S1 until the server has confirmed the
    // device's key. Needs a Dash app with TCP security. One DashioTCP in a sketch can have it. Adds flash only to
    // sketches that call it.
    void setSecurity(DashSecurityLevel level) { // Inline: S2's code is linked only into a sketch that asks for S2
        if (level == DASH_SEC_ENCRYPT_AND_KEY) {
            dashEnableS2();
        }
        setSecurityLevel(level);
    }
private:
    void setSecurityLevel(DashSecurityLevel level);
#endif
};

// ---------------------------------------- MQTT ---------------------------------------
enum MQTTstate {
    notReady,
    disconnected,
    connecting,
    serverConnected,
    subscribed
};

class DashioMQTT {
public:
    static const int MIN_INCOMING_BUFFER_SIZE = 512;
    // Size of the incoming message buffer. Set before WiFi connects (DashWiFi calls begin() on each connect);
    // values below MIN_INCOMING_BUFFER_SIZE are raised to it
    static int incomingBufferSize;
private:
    bool reboot = true;
    static MessageData data;
    WiFiClientSecure wifiClient;
#ifdef ESP32
    bool certCheck = false;  // enableCertCheck() was called: wifiClient has the CA, so begin() leaves it alone
    // Set by enableServerClock(): asks for the time at each login (message nullptr) and sets the clock from CLK
    void (*serverClock)(DashioMQTT *mqtt, MessageData *message) = nullptr;
    // Set by enableLayoutUpload() (DashioLayoutUploadESP.cpp): every received message goes to it first, and it returns
    // true for the ones it takes (CFG DASH, and the server's DATA CFG SVR_ACK/SVR_NACK); run() calls it with nullptr
    // to resend a piece that got no reply
    bool (*layoutUpload)(DashioMQTT *mqtt, MessageData *message) = nullptr;
    static void handleServerClock(DashioMQTT *mqtt, MessageData *message);
    // S2 (DashioS2ESP.cpp), reached through dashS2
    static void s2Login(DashioMQTT *mqtt);
    static void s2Message(DashioMQTT *mqtt, MessageData *message);
    friend void dashEnableS2();
    static void dataMqttBegin(DashioMQTT *mqtt); // Firmware updates (DashioFirmwareESP.cpp), reached through dashData
    friend void dashEnableFirmwareUpdates();
    // Set by enableCertificates() (DashioCertESP.cpp): chooses each connection's login (the certificate on 8885 or
    // the password on 8883), hears whether it worked, and runs the certificate's timers once a second
    const DashCertOps *certOps = nullptr;
    friend struct DashCertAccess;
#endif
    friend class DashioWiFi; // connectionLost() when WiFi drops
    MQTTClient mqttClient;
    unsigned long lastSentMessageTime;
    String mqttSendBuffer = ((char *)0);
    int mqttBuffersize = 0;
    int mqttConnectCount = 0;
    char *username = nullptr;
    char *password = nullptr;
    void (*processMQTTmessageCallback)(MessageData *messageData) = nullptr;
    void checkAndSendMQTTbuffer();
    void flushSendBuffer();
    bool publishMessage(const String& message, MQTTTopicType topic); // false if not connected or the publish failed
    void processConfig(const String& _dashboardID);
    void sendConfigPiece(const String& piece);
    void sendServerConfig();
    void handleMessage(MessageData *message);

    static void messageReceivedMQTTCallback(MQTTClient *client, char *topic, char *payload, int payload_length);
    void onConnected();
    void hostConnect();
    void setupLWT();
    bool taskMode();
    void notifyStatus(StatusCode statusCode);
    void connectionLost(MQTTstate newState); // To newState; mqttDisconnected once if it was connected
    void doBegin();
    void doEnd();
#ifdef ESP32
    // ESP32 task mode (esp32_mqtt_blocking == false): only mqttTask touches mqttClient, so loop() never
    // blocks on the broker. Other tasks hand messages over in mqttSendBuffer / pendingTopicBuffer
    // (under mtx); as before, a message is dropped if it can't be published.
    static std::mutex mtx;
    static MessageData rxMessage;           // run()'s copy of the last received message
    TaskHandle_t mqttTaskHandle = nullptr;
    String pendingTopicBuffer[will_topic];  // Non-data topics waiting for the task (index = MQTTTopicType)
    std::deque<StatusCode> pendingStatus;   // Status callbacks raised in the task, delivered from run()
    std::deque<String> configQueue;         // Layout pieces for the task. They are published first, without waiting
    volatile bool configActive = false;     // A layout is being queued, so other data waits until it has all been queued
    volatile bool beginRequested = false;
    volatile bool endRequested = false;

    static void mqttTask(void * parameter);
    void service();
    void sendPending();
    void queueConfig(const String& piece);
    bool takeMessage();
    void dispatchStatus();
#endif

    DashStore *dashStore = nullptr;
    int dashStoreSize = 0;

    // Alarms sent while the server isn't connected, oldest first (each ends in \n), sent after ONLINE and WHO at the
    // next login
    static const int ALARM_HOLD_MAX = 4;
    String heldAlarms = ((char *)0);
    uint8_t heldAlarmCount = 0;
    volatile bool alarmWaiting = false; // A new alarm is held: the next connection attempt isn't left to wait
    bool holdAlarm(const String& message);
    void keepAlarm(const String& message); // Under MQTT_LOCK
    void sendHeldAlarms();

public:
    DashioDevice *dashioDevice = nullptr;
    bool printMessages = false;
    bool sendRebootAlarm = false;
    char *mqttHost = DASH_SERVER;
    uint16_t mqttPort = DASH_PORT;
    bool wifiSetInsecure = true;
    MQTTstate state = notReady;
    bool esp32_mqtt_blocking = false;   // ESP32: false = MQTT runs in its own task so it never blocks loop(). Set before WiFi connects
    bool enableOnOffline = true;
    int dataQoS = DATA_QOS;
    int controlQoS = CONTROL_QOS;
    int keepAliveS = MQTT_KEEP_ALIVE_S; // Set before WiFi connects (applied in begin())
    int mqttTimeoutMs = MQTT_TIMEOUT_MS;

    DashioMQTT(DashioDevice *_dashioDevice, bool _sendRebootAlarm = false, bool _printMessages = false);
    DashioMQTT(DashioDevice *_dashioDevice, bool _sendRebootAlarm, bool _printMessages, int _mqttBufferSize);
    void setup(char *_username, char *_password);
    void addDashStore(ControlType controlType, String controlID = "");
    void sendMessage(const String& message, MQTTTopicType topic = data_topic);
    void sendAlarmMessage(const String& message);
    void checkConnection();
    void run();
    void sendWhoAnnounce();
    void setCallback(void (*processIncomingMessage)(MessageData *messageData));
    void begin();
    void end();
#ifdef ESP32
    // New in 1.5.0. Checks the MQTT server's certificate against ISRG Root X1 (Let's Encrypt), which the Dash server's
    // chains to, so your Dash login only goes to the real server. Call in setup(), before WiFi connects. Without it the
    // server isn't checked, as before 1.5.0, and a warning says so. A private broker must have a Let's Encrypt
    // certificate too. Adds about 2 KB of flash, only to sketches that call it. Certificate dates aren't checked (the
    // core's mbedTLS is built without them), so it works before the clock is set.
    void enableCertCheck();
    // New in 1.5.0. Sets the ESP32's clock (UTC) from the Dash server at each MQTT login: the library sends the clock
    // request (CLK) and sets the clock from the reply with settimeofday(), so time() and getLocalTime() give the time
    // for Event Logs and Time Graphs. The reply still reaches the incoming message callback as dashClock. Call in
    // setup(). Without it the sketch asks for the time itself, as before 1.5.0.
    void enableServerClock();
    // New in 1.5.0. When the Dash server asks a store and forward device for its layout, sends it in acknowledged
    // pieces, so a layout of any size reaches the server. Without it, the layout goes in one message, and one over about
    // 1890 characters isn't sent. Call in setup(), before wifi.begin()
    void enableLayoutUpload();
    // New in 1.5.0. Store and forward done by the library: at each login it asks the Dash server to hold the Dash
    // app's commands while the device is away (STE SAF), and once the held commands have been to the incoming
    // message callback (the server's SAF END, or 5 s without one) the status callback gets safEnded: send your
    // controls' states then, so the server keeps them, and a device that connects now and then can disconnect.
    // Includes enableLayoutUpload(). Call in setup(), before wifi.begin()
    void enableStoreAndForward();
#ifndef CONFIG_IDF_TARGET_ESP32H2
    // New in 1.5.0. Device certificate login: the device logs in to the Dash server with its own certificate instead
    // of its owner's password. It logs in with the password the first time, asks the server for a certificate for a
    // key it makes and keeps (sealed under the device's key, as enableEncryption()'s passwords), then logs in on port
    // 8885 with that. Once the certificate has worked the Dash password is erased, and the certificate is renewed by
    // itself in its last year (it lasts 5). The server is always checked (as enableCertCheck(), and the DashIO Server
    // CA on 8885), and the clock is set from the server (enableServerClock()). Pass dashProvision when the Dash login
    // comes from provisioning: the password is erased there, and a new Dash login from the app starts again. Call in
    // setup(), after dashProvision.load() and before wifi.begin(). Only for the Dash server, and one DashioMQTT in a
    // sketch. About 36 KB of flash (mbedTLS's key and certificate code), only in sketches that call it. See the guide
    void enableCertificates(DashioProvision &provision);
    // The same, for a Dash password written into the sketch (mqtt_con.setup(MQTT_USER, MQTT_PASSWORD)): it's never
    // used once the certificate works, but it stays in the firmware, and a warning says so
    void enableCertificates();
#endif
#endif
#ifdef ESP8266
    // TLS session resumption across deep sleep. Set before WiFi connects; the session must stay in memory (global or static).
    // The next connection offers the saved session, which skips most of the TLS handshake if the server still has it.
    void setTLSSession(BearSSL::Session *session);
    // Before deep sleep: closes the connection without an MQTT disconnect, so the server publishes the Last Will (OFFLINE),
    // and saves the TLS session in the setTLSSession() session. Call only after the last publish has been acknowledged.
    void closeForSleep();
    // Smaller TLS buffers to free RAM (default receive buffer is 16 KB). Set before WiFi connects. The device asks the server
    // for records no bigger than recvBytes (Max Fragment Length), which the dash server supports. A server that ignores the
    // request can send bigger records, and the connection then fails. recvBytes and xmitBytes are 512 to 16384, e.g. 4096 and 512.
    void setTLSBufferSizes(int recvBytes, int xmitBytes);
#endif
};

// ---------------------------------------- WiFi ---------------------------------------

class DashioWiFi {
private:
    DashioDevice *dashioDevice = nullptr;
    static bool oneSecond;
    int wifiConnectCount = 1;
    // What the status callback was last told: nothing yet, wifiConnected, or wifiDisconnected for this outage
    enum class Reported : uint8_t { nothing, connected, disconnected };
    Reported reported = Reported::nothing;
    void (*wifiConnectCallback)(void) = nullptr; // Deprecated
    DashioTCP *tcpConnection = nullptr;
    DashioMQTT *mqttConnection = nullptr;
    void applyPowerSave();
    void reportStatus(StatusCode statusCode);

#ifdef ESP32
    static void wifiOneSecondTask(void *parameter);
#endif
#ifdef ESP8266
    Timer<> timer;
    static bool onTimerCallback(void *argument);
#endif


public:
    DashioWiFi(DashioDevice *_dashioDevice = nullptr);
    uint16_t connectTimeoutS = 300; // 5 mins
    // ESP32 only. false = WiFi power save (modem sleep) off: the radio stays awake, so the router never holds back
    // packets for the ESP32, which cuts MQTT/TCP delays when BLE is also in use. It costs power: set true for battery
    // devices. Set before begin(); a change later takes effect the next time the WiFi connects.
    bool powerSave = false;

    void attachConnection(DashioTCP *_tcpConnection);
    void attachConnection(DashioMQTT *_mqttConnection);
    void detachTcp();
    void detachMqtt();
    void setOnConnectCallback(void (*connectCallback)(void)); // Deprecated
    void begin(char *ssid, char *password);
    void run();
    void end();
    String macAddress();
    String ipAddress();
};
#endif

// ---------------------------------------- BLE ----------------------------------------

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32S2)

class DashioBLE;
// Session security on BLE: set by DashioBLE::setSecurity() (DashioBLE_sec_ESP.cpp), so a sketch that doesn't call it
// carries none of it
struct DashBleSecOps {
    void (*handle)(DashioBLE *ble, MessageData *message, bool fromEncrypted); // Every received message
    void (*broadcast)(DashioBLE *ble, const String& message);                // sendMessage(): authenticated apps only
    void (*started)();                                                        // begin(): recommends S2 when only S1 is on
};

#if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
enum BLEauthState {
    BLE_NOT_AUTH,
    BLE_AUTH_REQ_CONN,
    BLE_AUTH_FAIL,
    BLE_AUTHENTICATED
};

struct BLEclientHolder {
    uint16_t connectionHandle = 65535;
    bool active = false;
    BLEauthState authState = BLE_NOT_AUTH;
};
#endif

class DashioBLE {
private:
#if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
    static NimBLEServer *pServer;
    static NimBLECharacteristic *pCharacteristic;
    static NimBLEAdvertising *pAdvertising;
    static uint8_t advNotActiveCount;

    void bleNotifyValue(const String& message);
    void processConfig(const String& _dashboardID);
    void sendMessage(const String& message, bool cfgOverride);
#else
    static void messageReceivedCallback(uint16_t conn_handle, char *message, uint16_t length);
    void processConfig(BLEclientHolder *connection, const String& _dashboardID);
    void sendMessage(BLEclientHolder *connection, const String& message, bool cfgOverride);
#endif

    bool secureBLE = false;
    bool isConfig = false;

    // Session security (setSecurity()). With it on, run() hands every message to secOps->handle, which handles WHO,
    // CONNECT, SEC and ENC, and passes anything else on only from an app that has passed the key exchange (its
    // BLEclientHolder marked BLE_AUTHENTICATED; a disconnect clears it). All of it is in DashioBLE_sec_ESP.cpp
    const DashBleSecOps *secOps = nullptr;
    static void secHandle(DashioBLE *ble, MessageData *message, bool fromEncrypted);
    static void secBroadcast(DashioBLE *ble, const String& message);
    void setSecurityLevel(DashSecurityLevel level); // setSecurity() without S2's part
    int clientIndex(uint16_t connHandle);
    void sendTo(int index, const String& message);

    void initialiseClientHolders();
    static void checkConnectionTask(void * parameter);

    static MessageData rxMessage; // run()'s copy of the last received message, so the BLE task can parse the next one into data
    bool takeMessage();

    // BLE Button Enable (enableButton()): run() calls buttonHook; all of it is in DashioBLEButtonESP.cpp, but
    // setAdvertising() and disconnectAll(), which each BLE implementation has
    void (*buttonHook)(DashioBLE *ble) = nullptr;
    static void buttonTick(DashioBLE *ble);
    static void buttonBleOn(DashioBLE *ble, unsigned long now);
    static void buttonBleOff(DashioBLE *ble, bool disconnect);
    void setAdvertising(bool on); // Starts or stops advertising, and keeps it as set
    void disconnectAll();         // Ends every phone's connection

    uint8_t reportedClients = 0; // Connected phones last reported to the status callback (bleConnected, bleDisconnected)
    void reportClients();

public:
#if defined(CONFIG_IDF_TARGET_ESP32) || defined(USE_NIMBLE)
    static uint32_t passKey;
    static BLEclientHolder *bleClients;
    static uint8_t maxBLEclients;
    bool notificationComplete = true;
#endif

    DashioDevice *dashioDevice = nullptr;
    static bool printMessages;
    static MessageData data;
    void (*processBLEmessageCallback)(MessageData *messageData) = nullptr;

    static std::mutex mtx;

    DashioBLE(DashioDevice *_dashioDevice, bool _printMessages = false);
    DashioBLE(DashioDevice *_dashioDevice, bool _printMessages, uint8_t _maxBLEclients);
    void sendMessage(const String& message);
    void run();
    void end();
    void setCallback(void (*processIncomingMessage)(MessageData *messageData));
    void begin(uint32_t _passKey = 0);
    String macAddress();
    void advertise();
    bool isConnected();
    void setPassKey(uint32_t _passKey);
    // New in 1.5.0. BLE Button Enable, the Dash app's setting (in its provisioning menu, with BBE in the layout's
    // deviceSetup): while it's on, BLE is off (not advertising) until the button is pressed, then on for timeoutS
    // seconds, and for that long after the last phone disconnects; a press while it's on turns it off. While it's
    // off, BLE is always on. The setting is saved; defaultOn is its value until the app first sets it. pin is a button
    // to ground, read with the pin's pull-up in run(); -1 for none, then call buttonPressed() from your own button.
    // holdToFactoryReset: holding the pin's button 10 s calls dashFactoryReset(). Call before begin(). The app's
    // setting reaches it through dashProvision.processMessage(). Turned on over BLE, it applies once the phone
    // disconnects
    void enableButton(int pin, bool defaultOn = false, uint16_t timeoutS = 30, bool holdToFactoryReset = false);
    // New in 1.5.0. A press of a button that enableButton() doesn't read (pin -1): call it once per press
    void buttonPressed();
    // New in 1.5.0. Whether BLE is on now (advertising or connected): false while BLE Button Enable holds it off
    bool isOn();
    // New in 1.5.0. Session security S1: the Dash app and the device agree a key for each connection (X25519, then
    // AES-256-GCM), the app sends passwords encrypted, and only an app that passes the key exchange gets anything
    // but WHO. Call before begin() with DASH_SEC_ENCRYPT_ONLY, or DASH_SEC_ENCRYPT_AND_KEY for S2: the same, with a
    // key for this device from the Dash server instead of the built-in one, so only apps on the owner's account (or
    // one shared with it) can connect. S2 needs MQTT to the Dash server, and stays at S1 until the server has
    // confirmed the device's key. Needs a Dash app with session security. Replaces the passkey: with it on, the
    // passkey isn't asked for. Adds about 11 KB of flash, only to sketches that call it.
    void setSecurity(DashSecurityLevel level) { // Inline: S2's code is linked only into a sketch that asks for S2
#ifndef CONFIG_IDF_TARGET_ESP32H2 // S2's key comes through MQTT, and the H2 has no WiFi: S1 (setSecurityLevel())
        if (level == DASH_SEC_ENCRYPT_AND_KEY) {
            dashEnableS2();
        }
#endif
        setSecurityLevel(level);
    }

    static bool setConnectionActive(uint16_t conn_handle);
    static void setConnectionInactive(uint16_t conn_handle);
    static void setConnectionAuthState(uint16_t conn_handle, BLEauthState authState);
};
#endif

// --------------------------------------- Soft AP -------------------------------------

class DashioSoftAP {
private:
    DashioTCP *tcpConnection = nullptr;
    uint16_t originalTCPport = 5000;

public:
    bool begin(const String& password);
    void attachConnection(DashioTCP *_tcpConnection);
    void end();
    bool isConnected();
    void run();
};

// -------------------------------------------------------------------------------------

#endif
#endif
