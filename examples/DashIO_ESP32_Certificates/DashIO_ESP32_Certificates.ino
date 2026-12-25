/*
 * Dash demonstration project for an ESP32 that logs in to the Dash server with its own certificate (New in DashioESP
 * 1.6.0): BLE for setting it up from the Dash app (provisioning), and MQTT through the Dash server.
 *
 * mqtt_con.enableCertificates(dashProvision) does it all (see "Device Certificates" in the guide):
 * 1. The first login is with the Dash username and password, set from the app.
 * 2. The device makes a key, kept encrypted in flash, and asks the Dash server for a certificate for it.
 * 3. It logs in again with the certificate, on port 8885. Once that has worked, the Dash password is erased from the
 *    device: a lost or opened device no longer holds your account password, and the owner can cut it off alone by
 *    revoking its certificate in the app.
 * 4. In the certificate's last year (it lasts 5) the device renews it by itself.
 * A new Dash login from the app starts again from step 1, with a new key. A factory reset erases the key and certificate.
 *
 * Also turned on here: BLE session security (ble_con.setSecurity()), and the WiFi and Dash passwords kept encrypted in
 * flash (dashProvision.enableEncryption()). enableCertificates() checks the Dash server's certificate and sets the clock
 * from it (as enableCertCheck() and enableServerClock()).
 *
 * Too big for the default partition scheme on every ESP32 (just over it on the S3). Choose one with more room for the
 * app in Tools > Partition Scheme, for example Minimal SPIFFS. See "Partition Scheme" in the guide. Not for the
 * ESP32-S2 (no Bluetooth).
 *
 * The logins below are only the defaults for the first start. After that, set them from the Dash app: connect over BLE,
 * then in the device's menu set the WiFi and the Dash login.
 *
 * A button in the Dash app toggles LED_PIN and adds one to a counter, shown in a text box.
 * Uses the serial monitor to show what is going on (115200 baud). Passwords and keys are never printed.
 */

#include "DashioESP.h"
#include "DashioProvisionESP.h"

#define DEVICE_TYPE "ESP32_Cert_Type"
#define DEVICE_NAME "Dash Certificate"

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
DashMQTT      mqtt_con(&dashDevice, true, true); // Reboot alarm, print messages
DashWiFi      wifi;

bool buttonValue = false;
int counter = 0;

// A reply goes back on the connection the message came from
void sendMessage(ConnectionType connectionType, const String& message) {
    switch (connectionType) {
    case BLE_CONN: ble_con.sendMessage(message); break;
    case MQTT_CONN: mqtt_con.sendMessage(message); break;
    default: break;
    }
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
    ble_con.sendMessage(message);
    mqtt_con.sendMessage(message);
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
    case dashClock: // The clock has just been set from the Dash server
        break;
    default:
        dashProvision.processMessage(messageData); // Name, WiFi, Dash login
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
    ble_con.setSecurity(DASH_SEC_ENCRYPT_ONLY);
    ble_con.begin();

    mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
    mqtt_con.setCallback(&processIncomingMessage);
    mqtt_con.enableCertificates(dashProvision); // After load(): the password is erased there once the certificate works
    wifi.attachConnection(&mqtt_con);

    wifi.begin(dashProvision.wifiSSID, dashProvision.wifiPassword);
}

void loop() {
    ble_con.run();
    wifi.run();
}
