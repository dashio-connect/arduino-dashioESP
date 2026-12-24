/*
 * Dash demonstration project for an ESP32 with DashIO's security features turned on (New in DashioESP 1.6.0): BLE, TCP
 * on the local network and MQTT through the Dash server, as one device, with its WiFi and Dash logins and its name set
 * from the Dash app (provisioning).
 *
 * Original ESP32, C3 and C6: too big for the default partition scheme. Choose one with more room for the app in
 * Tools > Partition Scheme, for example Minimal SPIFFS. See "Partition Scheme" in the guide.
 * ESP32-S3: fits the default scheme, but uses about 99% of it, so adding anything needs a bigger app partition too.
 *
 * Security turned on here (see "Security Warnings" in the guide, which links to each feature's section):
 * - BLE session security (ble_con.setSecurity()): the Dash app and the device agree a key for each connection, the
 *   app sends passwords encrypted, and only an app that passes the key exchange can use the device over BLE.
 * - TCP session security (tcp_con.setSecurity()): the same key exchange on the local network, then every message
 *   encrypted, both ways. Before it, a TCP client gets only WHO answered.
 * - Both at S2 (DASH_SEC_ENCRYPT_AND_KEY): the key exchange uses a key made for this device and stored by the Dash
 *   server, so only apps on the owner's Dash account (or one shared with it) can connect. Until the server has
 *   confirmed the key, at the first MQTT login, BLE and TCP use S1 (the built-in key). For S1 only, use
 *   DASH_SEC_ENCRYPT_ONLY. A new Dash account set from the app forgets the key, and a new one is made.
 * - The WiFi and Dash passwords are kept encrypted in flash (dashProvision.enableEncryption()). Passwords a sketch
 *   stored before are encrypted at the first start. If you later build a sketch for this board without that call, it
 *   finds no passwords: set them again from the Dash app.
 * - The Dash server's certificate is checked before the login is sent (mqtt_con.enableCertCheck()).
 * - The clock is set from the Dash server at each login (mqtt_con.enableServerClock()).
 *
 * The logins below are only the defaults for the first start. After that, set them from the Dash app: connect over BLE,
 * then in the device's menu set the WiFi and the Dash login. The TCP port (5650 by default) can be set from the app too.
 *
 * A button in the Dash app toggles LED_PIN and adds one to a counter, shown in a text box.
 * Uses the serial monitor to show what is going on (115200 baud). Passwords are never printed.
 */

#include "DashioESP.h"
#include "DashioProvisionESP.h"

#define DEVICE_TYPE "ESP32_Secure_Type"
#define DEVICE_NAME "Dash Secure"

#ifdef LED_BUILTIN
#define LED_PIN LED_BUILTIN
#else
#define LED_PIN 2 // Most original ESP32 development boards
#endif

// Defaults for the first start only: afterwards the app sets them (provisioning)
#define WIFI_SSID      "yourWiFiSSID"
#define WIFI_PASSWORD  "yourWiFiPassword"
#define MQTT_USER      "yourMQTTuserName"
#define MQTT_PASSWORD  "yourMQTTpassword"

const char configC64Str[] PROGMEM =
"lVPbbtswDP2VQK8T1ly7rW/xJZfVcVJbSwcMwyDbii3UkQJZzqVF/32UL23arA+DYJgmD2nxkOcJeZaHbn79xujWX1q1FXpOUFvE"
"/UnAekJlyRN0g6JPTpo9ft8Hh2tnzK9G+2HqijuEUSyFVjKfOwAi3R54dlQxoSuHszaOUnBdwBeYmuucGWT1xihjPM10QDWX6Kb7"
"uTcyp4GtZMHBLwDuL33XZLOjHuc8NS7b9YkbgHMj1ZbqV9CpzbuoulMs5kVVsYvRQ5SQ0469Jh54orOXpGH/6+hLD6PjRbkqMITO"
"c1mw2yhZipAJ4Eirkj0Ddc684XAxXjWG6/+oLW85rY3x2mkpt0mDt73GcNbr+4r8Qp8quqxxOLcN2VrlC3qcAOchf4RIrw+dpIon"
"tszLrQCW+3DnIoMR1J76WhiJcvsC6b2dWj0kU9qSKmEKcFKZn+Y0fmgjD6lI2sB9xjVrAh+CiaKiqFYhPlV8xw1ySrkoIqnk2To0"
"idVWWPLYFl1QJWFab4MXhU37gTxAY4PBGfSMpGuMOHTs0201bikYqgc1bhRgzwLS7P00WM1q0yLEP5eAe1hmk/g6Cm/tq5hdrb3+"
"aOUZCbRTms2nMw8eAj652bRdOHzbmSp6eicWqxJLVGothStolLOkHZYULwywhJfbTphTzTpWXrJ/6eudiAZdOJdS+0BTl3IZfDOn"
"Vls9m/9VxhnZnrlaxyrzqKLcItNGE/YElPCEErbnMQuZLneAFpCED3zDsY53f3ZSaZzQIsOW52Jir/DijhhyYZmdKm/N2aFZ6E0a"
"sD2swPPzXw==";


const char *BUTTON_ID = "B01";
const char *TEXT_BOX_ID = "T01";

DashDevice    dashDevice(DEVICE_TYPE, configC64Str, 3);
DashProvision dashProvision(&dashDevice);
DashBLE       ble_con(&dashDevice, true); // true: print messages
DashTCP       tcp_con(&dashDevice, true);
DashMQTT      mqtt_con(&dashDevice, true, true); // Reboot alarm, print messages
DashWiFi      wifi;

bool buttonValue = false;
int counter = 0;

// A reply goes back on the connection the message came from
void sendMessage(ConnectionType connectionType, const String& message) {
    switch (connectionType) {
    case BLE_CONN: ble_con.sendMessage(message); break;
    case TCP_CONN: tcp_con.sendMessage(message); break;
    case MQTT_CONN: mqtt_con.sendMessage(message); break;
    default: break;
    }
}

// What every connection should see
void sendToAll(const String& message) {
    ble_con.sendMessage(message);
    tcp_con.sendMessage(message);
    mqtt_con.sendMessage(message);
}

void sendData(ConnectionType connectionType) {
    String message = dashDevice.getButtonMessage(BUTTON_ID, buttonValue);
    message += dashDevice.getTextBoxMessage(TEXT_BOX_ID, String(counter));
    sendMessage(connectionType, message);
}

void processButtonPress() {
    counter += 1;
    buttonValue = !buttonValue;
    digitalWrite(LED_PIN, buttonValue);
    String message = dashDevice.getButtonMessage(BUTTON_ID, buttonValue);
    message += dashDevice.getTextBoxMessage(TEXT_BOX_ID, String(counter));
    sendToAll(message);
}

void processIncomingMessage(MessageData *messageData) {
    switch (messageData->control) {
    case status:
        sendData(messageData->connectionType);
        break;
    case button:
        if (messageData->idStr == BUTTON_ID) {
            processButtonPress();
        }
        break;
    case dashClock: // The clock has just been set from the Dash server (enableServerClock)
        break;
    default:
        dashProvision.processMessage(messageData); // Name, WiFi, Dash login, TCP port
        break;
    }
}

// After the app has set the name or a login. commsChanged: a login, so connect again
void onProvisionCallback(ConnectionType connectionType, const String& message, bool commsChanged) {
    sendMessage(connectionType, message);
    if (commsChanged) {
        mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
        wifi.begin(dashProvision.wifiSSID, dashProvision.wifiPassword);
    } else {
        mqtt_con.sendWhoAnnounce(); // The Dash server gets the new name
    }
}

void setup() {
    pinMode(LED_PIN, OUTPUT);
    Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0); // Native USB: don't stall when the serial monitor is closed. See the Troubleshooting notes in the guide
#endif

    DeviceData defaultDeviceData = {DEVICE_NAME, WIFI_SSID, WIFI_PASSWORD, MQTT_USER, MQTT_PASSWORD};
    dashProvision.enableEncryption(); // Before load(): passwords kept encrypted
    dashProvision.load(&defaultDeviceData, &onProvisionCallback);

    dashDevice.setup(wifi.macAddress()); // Unique device ID: the WiFi MAC address. The name comes from provisioning
    Serial.print(F("Device ID: "));
    Serial.println(dashDevice.deviceID);

    ble_con.setCallback(&processIncomingMessage);
    ble_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY); // S2: S1 until the Dash server has confirmed the device's key
    ble_con.begin();

    mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
    mqtt_con.setCallback(&processIncomingMessage);
    mqtt_con.enableCertCheck();   // Only the real Dash server gets the login
    mqtt_con.enableServerClock(); // time() gives UTC once MQTT has connected
    wifi.attachConnection(&mqtt_con);

    tcp_con.setCallback(&processIncomingMessage);
    tcp_con.setPort(dashProvision.tcpPort); // As set from the app (5650 by default)
    tcp_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY); // S2 as BLE; every message encrypted after the key exchange
    wifi.attachConnection(&tcp_con);

    wifi.begin(dashProvision.wifiSSID, dashProvision.wifiPassword);
}

void loop() {
    ble_con.run();
    wifi.run();
}
