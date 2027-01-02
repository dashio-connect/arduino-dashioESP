# DashIO

So, what is **DashIO**? It is a quick effortless way to connect your IoT device to your phone, tablet or iPad using the free **Dash IoT** app. It allows easy setup of controls such as Dials, Text Boxes, Charts, Graphs, Notifications..., from your IoT device. You can define the look and layout of the controls on your phone from your IoT device. There are three methods to connect to your phone; Bluetooth Low Energy (BLE), TCP or MQTT.

What is **dash** then? **dash** is an IoT platform based on an MQTT server with extra bits added in to allow you to store data, manage your devices, send notifications, share your devices, and save your **Dash** app setup.

## Discord Community

[![](https://img.shields.io/discord/1313341785430429747?color=5865F2&logo=Discord&style=flat-square)](https://discord.gg/fqvhNV3GQB)

Be a part of the DashIO community by joining our [Discord Server](https://discord.gg/fqvhNV3GQB)

## Documentation

For the **DashIO** ESP32 library documentation: <a href="https://dashio.io/guide-arduino-esp32">https://dashio.io/guide-arduino-esp32</a>

For the **DashIO** ESP8266 library documentation: <a href="https://dashio.io/guide-arduino-esp8266">https://dashio.io/guide-arduino-esp8266</a>

For the big picture on **DashIO**, take a look at our website: <a href="https://dashio.io">dashio.io</a>

For all documentation and software guides: <a href="https://dashio.io/documents">dashio.io/documents</a>


## Dash IoT Application

The **Dash** app is free and available for both Apple and Android devices. Use it to create beautiful and powerful user interfaces to your IoT devices.


<img src="https://dashio.io/wp-content/uploads/2020/11/IMG_4154.jpeg" width="200" />

<img src="https://dashio.io/wp-content/uploads/2020/12/IMG_4203.jpeg" width="600" />

## Release Notes

### 1.5.0 (unreleased)

Requires **Dashio** 1.3.0 or later.

- New, ESP32: *DashioMQTT::enableCertCheck()* checks the MQTT server's certificate (ISRG Root X1, Let's Encrypt), so your Dash login only goes to the real **dash** server. Off unless the sketch calls it; about 2 KB of flash when it does. See *Checking the Server's Certificate* in the ESP32 guide.
- New, ESP32: *DashioMQTT::enableServerClock()* sets the clock (UTC) from the **dash** server each time the MQTT connection is made, instead of the clock code the guide used to show. The clock message still reaches the sketch as *dashClock*. Off unless the sketch calls it. See *Setting the Clock from the Dash Server* in the ESP32 guide. The DashIO_ESP32 example now uses it instead of NTP.
- ESP32: without *enableCertCheck()*, a warning is printed once after start that the server's certificate isn't checked. *dashDevice.setSecurityWarnings(false)* turns it off.
- TCP: with message printing on, a connection refused because every TCP client is taken is now reported (*TCP connection refused: no free client slot*). Before, the Dash app just couldn't connect, for example while the Dash app on a computer held the only client. The DashIO_ESP32 example allows 2 TCP clients.
- Passwords are no longer printed: provisioning prints \*\*\*\* for the WiFi and Dash passwords, and *printMessages* shows \*\*\*\* in the app's setup messages.
- Provisioning: an SSID, username or password of the longest length allowed (32 characters, or 64 for a WiFi password) lost its last character when read back after a restart, so the device couldn't join the WiFi or log in; now kept whole. A field from the **Dash** app longer than that is cut to fit, where before it wrote past the end of its buffer. A device name is cut to 32 characters when set, as it's kept.
- The software guides say the layout revision (*CONFIG_REV*) is optional: with **Dashio** 1.3.0 the **Dash** app sees a changed layout by itself.
- ESP32-S3, C3 and C6: fix BLE messages longer than two BLE packets (such as large layouts) being sent wrong.
- ESP32-S3, C3 and C6: a BLE notification now waits for free BLE buffers, instead of NimBLE crashing and restarting the ESP32 when many messages arrive at once.
- The ESP32 guide explains the partition scheme: on an original ESP32, C3 or C6 the larger examples need a scheme with more room for the app, for example Minimal SPIFFS. On the S3 they fit the default scheme (DashIO_ESP32 uses about 97% of it), except DashIO_ESP32_Certificates, which needs Minimal SPIFFS there too.
- New, ESP32: *DashioProvision::enableEncryption()* keeps the WiFi and Dash passwords encrypted in flash (AES-256-GCM, under a random key made for each device). Passwords already stored are encrypted the first time the sketch starts with it, and the WiFi driver's own plain copy of the WiFi password is turned off (*WiFi.persistent(false)*) and erased. Off unless the sketch calls it; about 6 KB of flash and 600 bytes of RAM when it does. A sketch built without it can't read encrypted passwords, so the device must be provisioned again. See *Keeping the Passwords Encrypted* in the ESP32 guide.
- New, ESP32: *DashioBLE::setSecurity(DASH_SEC_ENCRYPT_ONLY)* turns on BLE session security S1: the **Dash** app and the device agree a key for each connection, the app sends passwords encrypted, and only an app that passes the key exchange can use the device. Replaces the passkey when on. Off unless the sketch calls it; about 14 KB of flash and 600 bytes of RAM when it does. See *BLE Session Security* in the ESP32 guide.
- New, ESP32: *DashioTCP::setSecurity(DASH_SEC_ENCRYPT_ONLY)* turns on TCP session security: the same key exchange as BLE, then every message encrypted, both ways; before it, only WHO is answered. Off unless the sketch calls it; about 17 KB of flash, or 6.5 KB beside BLE session security, when it does. See *TCP Session Security* in the ESP32 guide.
- New, ESP32: S2, per-device keys. *setSecurity(DASH_SEC_ENCRYPT_AND_KEY)* on BLE or TCP: the device makes a key of its own and gives it to the **Dash** server at each MQTT login, and once the server has confirmed it, only apps on the device's Dash account (or one shared with it) can pass the key exchange. S1 until then. The keys are kept encrypted in flash; another Dash account set from the app forgets them, and *DashioProvision::forgetS2Keys()* does too. Off unless the sketch asks for it; about 7.5 KB of flash on top of BLE and TCP session security when it does. See *Per-Device Keys (S2)* in the ESP32 guide.
- ESP32: security warnings. A sketch without BLE session security, TCP session security or *enableEncryption()* gets a warning in the serial monitor, once after start, naming the call that turns it on; with S1, S2 is recommended. As the certificate warning above (whose text names *mqtt_con*, as the examples do), *dashDevice.setSecurityWarnings(false)* turns them off. They cost 150 to 510 bytes of flash. See *Security Warnings* in the ESP32 guide.
- ESP32: fix new WiFi details set from the **Dash** app (provisioning) crashing and restarting the ESP32 when it reconnected, with TCP in the sketch: mDNS is now stopped before the WiFi restarts.
- The ESP32 guide has a board table (*Boards*): connections, BLE stack, partition scheme and the examples' sizes for each ESP32.
- New, ESP32: *DashioMQTT::enableLayoutUpload()* sends a store and forward device's layout to the **dash** server in acknowledged pieces of 1000 characters (*DATA CFG SVR_UPD*), so a layout of any size reaches it. Without it, the layout goes in one message as before, and one over about 1890 characters isn't sent: the serial monitor's message now names the call. Off unless the sketch calls it; about 2.4 KB of flash when it does. See *Sending the Layout to the Dash Server* in the ESP32 guide.
- New, ESP32: firmware updates from the **Dash** app. *DASH_FIRMWARE_DESC(manuID, modelID, fwVersion, name)* at file scope describes the firmware (as esp-idf-dashio's, at offset 288 of the *.bin*), and *dashEnableFirmwareUpdates()* in *setup()* turns updates on: the app pushes the *.bin* over BLE, TCP or MQTT (*DATA OTA*), or has the device fetch a version uploaded to the **dash** server. Only the same manuID and modelID, and not the running version, are taken. The device restarts after an update (the status callback gets the new *firmwareUpdated* first), and the new firmware is kept once a connection works within 30 minutes, or goes back to the previous one. Off unless the sketch calls it; about 15 KB of flash when it does. A sketch without it is about 300 bytes bigger (550 with session security) for the hooks in each connection. See *Firmware Updates from the Dash App* in the ESP32 guide.
- New, ESP32: *DashioMQTT::enableStoreAndForward()*: at each login the device asks the **dash** server to hold the app's commands while it's away (*STE SAF*), and the status callback gets the new *safEnded* once the held commands have been to the incoming message callback (the server's *SAF END*, or 5 s without one), after any layout upload: the time to send the controls' states, and for a device that connects now and then to disconnect. Includes *enableLayoutUpload()*. Off unless the sketch calls it; about 3.3 KB of flash with the layout upload. See *Store and Forward* in the ESP32 guide.
- New: *dashDevice.getPackageMessages(messages)* (Dashio 1.3.0) packs a *STATUS* reply's messages into *PKG* messages of at most 1400 characters. See *Sending Many Controls at Once* in the ESP32 guide.
- New: *dashProvision.enableReset()*: *processMessage()* then handles the app's reset (*RST*: replies, restarts 2 s later) and factory reset (*RST FRST*: replies, then erases everything stored and restarts), for sketches that pass them on; a sketch's own *case resetDevice:* still comes first. Off unless the sketch calls it. *dashFactoryReset()* for the sketch's own factory reset. See *Reset and Factory Reset* in the ESP32 and ESP8266 guides.
- New: the app's provisioning menu reaches the sketch's callback as *provisionDevice* (*PROV*), for settings of its own there, with *dashProvision.enableProvisioningMenu()* (or any feature below that reads messages of its own). See *The Provisioning Menu* in the ESP32 guide.
- New, ESP32: *ble_con.enableButton(pin)*: BLE Button Enable, the app's setting (*BBE*): while it's on, BLE is off until the button is pressed, then on for 30 s and that long after the last phone disconnects. The library reads the button, or the sketch calls *buttonPressed()*; holding it 10 s can factory reset. Off unless the sketch calls it; about 3 KB of flash. See *BLE Button Enable* in the ESP32 guide.
- New: *dashDevice.getDebugLogMessage(text, color)* (Dashio 1.3.0): a line for the app's debug log (*DASH_DBG*). See *The Dash App's Debug Log* in the ESP32 guide.
- *enableLayoutUpload()* now takes only *DATA CFG* replies, so other *DATA* messages reach the sketch's callback (or the firmware update).
- New example *DashIO_ESP32_Secure*: BLE, TCP and MQTT with provisioning and DashIO's security features turned on (BLE and TCP at S2).
- New, ESP32: device certificates. *DashioMQTT::enableCertificates(dashProvision)*: the device logs in to the **dash** server with its owner's password once, asks the server to sign a certificate for a key it makes (*DATA CRT SVR_CSR*), then logs in with the certificate on port 8885 and erases the Dash password. It renews the certificate in its last year (they last 5), and a new Dash login from the app starts again with a new key. The key and certificate are kept encrypted in flash, under the device's key. The **Dash** app can read the certificate state (*REQUEST INFO*); setting one up from the app gets ERR 20 for now. *enableCertificates()* without *dashProvision* for a password written into the sketch, with a warning that it stays in the firmware. Off unless the sketch calls it; about 36 KB of flash when it does. A sketch without it gets a warning that the login uses the password, and is 100 to 150 bytes bigger for the hooks. See *Device Certificates* in the ESP32 guide.
- Firmware updates and device certificates can both be on: the features that take *DATA* messages now pass on to each other, whichever was turned on first.
- New example *DashIO_ESP32_Certificates*: BLE provisioning and MQTT logging in with a device certificate.
- New, ESP32: more status events (*dashDevice.setStatusCallback()*): *bleConnected*, *bleDisconnected*, *tcpConnected*, *tcpDisconnected*, *mqttLoginRefused* (the login or a device certificate refused), *clockSet* (*enableServerClock()*), *certificateInstalled* and *certificateRefused*. See *Status Events* in the ESP32 guide.
- Changed: *wifiDisconnected* now comes once each time WiFi drops (and still before the restart if WiFi never connected), and *mqttDisconnected* once each time the MQTT connection is lost, WiFi dropping included (and still after each failed 10 second retry). Before, *wifiDisconnected* came only just before the restart after *connectTimeoutS*, and *mqttDisconnected* only after failed retries. A sketch that acted on them now hears of every drop.
- Alarms sent while the MQTT connection is down are no longer lost: up to 4 are held (the oldest dropped) and sent after *WHO* at the next login, which is tried straight away. Both *sendAlarmMessage()* and *sendMessage(message, alarm_topic)*. About 600 bytes of flash and 20 bytes of RAM.
- Provisioning: the app's *NAME ?* brings back the sketch's own name (the *deviceName* in the *DeviceData* given to *load()*), and the device type is stored, so a name set from the app is forgotten when firmware with another device type starts (the logins are kept; a device from an earlier release keeps its name). See *The Device Name* in the ESP32 and ESP8266 guides.
- ESP32 guide, *Boards*: on an ESP32-S3, C3 or C6 using its own USB port for *Serial*, *Serial.setTxTimeoutMs(0)* stops a sketch that prints a lot from slowing down while no serial monitor is open.

- ESP32: WiFi now tries again every 10 s after a failed connect (for example a router turning down the right password once or twice, *AUTH_FAIL*), where the ESP32 core gives up. Before, the ESP32 stayed off WiFi until the 5 minute restart.
- New, ESP32: *dashSetS2Hint(call)*, for a library built on DashioESP: the S2 warning then names that library's own call instead of *ble_con.setSecurity()* or *tcp_con.setSecurity()*.
- New, ESP32 with PSRAM: *dashUsePSRAM()*, called first in *setup()*, puts mbedTLS (the TLS connection to the **dash** server) and allocations of 512 bytes or more in PSRAM, leaving internal RAM for BLE and WiFi. On an ESP32-S3 with BLE, TCP and MQTT and the security features, the lowest free internal RAM at the login goes from about 35 KB to 89 KB. Returns false without PSRAM. Its own file: sketches that don't call it are unchanged. The ESP32 guide's new *PSRAM and Internal RAM* section says when to use it, and to use BLE with one of TCP or MQTT on boards without PSRAM.

### 1.4.1 (11 December 2026)

- Store and Forward devices send their layout to the **dash** server when it asks for it. Layouts must fit in one MQTT message (about 1890 characters). Requires **Dashio** 1.2.6 or later.
- Fix MQTT messages being dropped when send batching is on, so large layouts arrive complete.
- *DashioMQTT::end()* now publishes all waiting messages before disconnecting, so a device that sends its readings and then sleeps doesn't lose them.
- ESP8266: TLS session resumption for faster connections after deep sleep. See *setTLSSession()* and *closeForSleep()* in the ESP8266 guide.
- ESP8266: *DashioMQTT::setTLSBufferSizes()* shrinks the TLS buffers to free about 12 KB of RAM. Needs a server that supports smaller TLS records, as the **dash** server does.
- ESP32: fix the TCP server refusing connections after a WiFi dropout, until the device was restarted. The TCP server and mDNS now restart each time WiFi reconnects, so the Dash app can reconnect over TCP and find the device again.

### 1.4.0 (1 November 2026)

- ESP32 MQTT now runs in its own task so it no longer blocks *loop()*. Set *esp32_mqtt_blocking = true* for the previous behaviour.
- Added *DashioMQTT::incomingBufferSize* to set the incoming MQTT buffer size (default and minimum 512 bytes). Requires **Dashio** 1.2.5 or later.
- ESP32 WiFi power save is now off by default, which removes multi-second MQTT and TCP delays when BLE is also used. This uses more power. Set *wifi.powerSave = true* before *wifi.begin()* to restore power saving.
- MQTT keep alive increased to 60 s, adjustable with *keepAliveS* and *mqttTimeoutMs*.
- Slower BLE advertising interval (152.5 ms) to improve WiFi performance when BLE and WiFi are used together.
- Fix crash when a BLE client disconnects before its message is processed.
- Fix lost and corrupted BLE messages.
- Fix off-by-one in the mDNS service name buffer.
- Fix large layouts sometimes arriving incomplete over ESP32 MQTT. Layout pieces are now sent first, ahead of other messages, and messages wait for room (up to 3 s) instead of being dropped.
- Fix TCP blocking *loop()* when a phone leaves the WiFi without closing its connection. A client that stops taking data is now dropped when a write times out, so other phones can still connect.
- Examples use *setStatusCallback* instead of the deprecated *setOnConnectCallback*. The guides now explain how to set the clock from the Dash server.

### 1.3.2 (14 October 2026)

- Fix BLE init crash
- Allow MQTT QoS to be adjustable and Online/Offline messages to be optional

### 1.3.1 (8 October 2026)

- Repair ESP8266 compile linker

### 1.3.0 (26 November 2025)

- Added direct BLE stack NimBLE functionality. Only the original ESP32 uses NimBLE-Arduino. All others use the new functionality.

### 1.2.18 (21 July 2025)

- Improved BLE passkey pairing and bonding 

### 1.2.17 (9 July 2025)

- Fix BLE problems 

### 1.2.15 (8 April 2025)

- Use NimBLECharacteristicCallbacks onStatus callback to slow low down BLE messages during config to prevent buffer overflow.

### 1.2.14 (18 March 2025)

- Extend MQTT timeouts for slow network conditions

### 1.2.13 (8 March 2025)

- Added *connectTimeoutS* attribute to WiFi connection; the number of seconds of failed WiFi connection before the ESP reboots. Set to 0 to disable reboot.

### 1.2.12 (31 January 2025)

- Fix BLE restart advertising that is causing failure to reconnect.

### 1.2.11 (11 January 2025)

- Fix BLE incoming message errors associated with some Android phones/tablets.
- Fix BLE authentication completion.
- Make sure incoming BLE messages are correctly reported as BLE, not MQTT.

### 1.2.10 (5 January 2025)

- Fix "mutex" error now occurring for Arduino ESP32 boards V3.1.0

### 1.2.9 (30 December 2024)

- Fix BLE data corruption issues

### 1.2.8 (28 December 2024)

- Tidy up for NimBLE modifications

### 1.2.7 (28 December 2024)

- Fix for NimBLE task priority issue

### 1.2.6 (26 December 2024)

- Fix intermittent BLE message corruption

### 1.2.5 (18 December 2024)

- Fix BLE client allocation bug

### 1.2.4 (16 December 2024)

- Keeping pace with changes to NimBLE 2.1.0, with a fix to config (layout) downloading

### 1.2.3 (12 December 2024)

- Migrated to NimBLE 2.0.0

### 1.2.2 (11 December 2024)

- Fix change of use of compiler directive #endif by some Arduino IDE installations

### 1.2.1 (1 October 2024)

- Updated library properties

### 1.2.0 (30 September 2024)

- Release to Arduino library

