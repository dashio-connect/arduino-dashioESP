<h1 id="toc_0">Dash IoT Guide (ESP32)</h1>

**31 October 2026**

This guide demonstrates how to make BLE, TCP and MQTT connections to an ESP32 IoT device using the Arduino or PlatformIO IDE and the **DashIO** Arduino library. It also shows how to load user controls (widgets) into your mobile device to monitor and control an IoT device.

<p>The MQTT connection discussed in this guide is SSL/TLS enabled and we highly recommend that you only use SSL/TLS connections. The <strong>Dash</strong> MQTT server only accepts SSL connections.</p>

<h2 id="toc_1">Getting Started</h2>

<p>For the big picture on <strong>Dash</strong>, take a look at our website: <a href="https://dashio.io">dashio.io</a></p>

<p>For the <strong>Dash</strong> arduino library: <a href="https://github.com/dashio-connect/arduino-dashioESP">github.com/dashio-connect/arduino-dashioESP</a></p>

<h2 id="toc_2">Requirements</h2>

<p>Grab an ESP32 board, Arduino IDE and follow this guide. The examples in this guide should work on ESP32 development boards available for the Arduino IDE.</p>

You will need to install the <strong>Dash</strong> app on your mobile phone or tablet. 

If you'd like to connect to your IoT devices through the **Dash** MQTT broker, setup an account on the <a href="https://dashio.io">dashio.io</a> website.

<h2 id="toc_3">Install</h2>

<h3 id="toc_4">Arduino IDE</h3>

If you haven't yet installed the ESP32 Arduino IDE support from espressif, please check the following link for instructions: <a href="https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html">https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html</a>

You will need to add the **DashioESP** library into your project.  It is included in the Arduino IDE Library manager. Search the library manager for the library titled "DashioESP" and install. The Arduino IDE may also ask you to install the following libraries (dependencies). Please make sure they are all installed from the Arduino IDE Library Manager.

- **Dashio** is the core messaging library used to manage messages.
- **MQTT** by Joël Gähwiler is required for MQTT messaging.
- **Preferences** by Volodymyr Shymanskyy, which the library lists for the ESP8266. On the ESP32 the core's own Preferences, used for storing the WiFi and Dash logins, is used instead.
- **NimBLE-Arduino** by h2zero is required for BLE messaging only for the original ESP32. It is not required for all newer ESP32 variants (e.g. ESP32-S3).

<h3 id="toc_partition">Partition Scheme</h3>

<p>A sketch with BLE, WiFi and MQTT is large: more than the 1.25 MB that the default partition scheme leaves for the sketch on an original ESP32, ESP32-C3 or ESP32-C6. The Arduino IDE then stops with <strong>Sketch too big</strong>. The <strong>DashIO_ESP32</strong>, <strong>DashIO_ESP32_Toggle_LED</strong>, <strong>DashIO_ESP32_Secure</strong>, <strong>DashIO_ESP32_Certificates</strong> and <strong>DashIO_ESP32_temperature</strong> examples, and <strong>DashioCommsKnobDial</strong> in the <strong>DashioCommsESP</strong> library, all need more.</p>

<p>Choose a partition scheme with more room for the app in <strong>Tools &gt; Partition Scheme</strong>. For example, <strong>Minimal SPIFFS</strong> gives the sketch about 1.9 MB and keeps over-the-air (OTA) firmware updates, while <strong>Huge APP</strong> gives 3 MB but no OTA updates.</p>

<p>Your WiFi and Dash settings are kept when you change to either of these: they are stored in the same place in flash (NVS). Check how much room a scheme leaves for files if your sketch stores any (Minimal SPIFFS leaves 128 KB).</p>

<p>The ESP32-S3 builds the examples with the default scheme, though close to its limit: <strong>DashIO_ESP32</strong> uses about 97% of it, and <strong>DashIO_ESP32_Secure</strong> about 99%. The one exception is <strong>DashIO_ESP32_Certificates</strong>, just over the limit (about 3 KB too big), so on the S3 it needs Minimal SPIFFS too. Adding much to a sketch on the S3, device certificates included, needs a bigger app partition, for example Minimal SPIFFS.</p>


<h3 id="toc_psram">PSRAM and Internal RAM</h3>

<p>BLE, WiFi and the TLS connection to the <strong>dash</strong> server all need the ESP32's internal RAM, and there isn't much of it. BLE takes about 75 KB, and the TLS login about 40 KB more while it connects. A sketch with BLE, TCP and MQTT, and the security features on, is close to running out: on an ESP32-S3 with device certificates the free internal RAM at the login falls to about 5 KB, and if it runs out the MQTT connection fails with <code>E = -3</code> (with <strong>Core Debug Level</strong> "Info": <code>SSL - Memory allocation failed</code>).</p>

<p><strong>If your board has PSRAM</strong> (many ESP32-S3 boards, and original ESP32 boards with a WROVER module), turn it on in <strong>Tools &gt; PSRAM</strong> (ESP32-S3: <strong>QSPI PSRAM</strong> or <strong>OPI PSRAM</strong>, depending on the module; original ESP32: <strong>Enabled</strong>), and call <code>dashUsePSRAM()</code> first in <code>setup()</code>:</p>

```
void setup() {
    dashUsePSRAM(); // First: memory taken before it stays in internal RAM
    Serial.begin(115200);
    ...
}
```

<p><code>dashUsePSRAM()</code> puts mbedTLS (the TLS connection's buffers and handshake) and every allocation of 512 bytes or more in PSRAM first, and in internal RAM when PSRAM is full. On an ESP32-S3 with BLE, TCP and MQTT and all the security features, the lowest free internal RAM at the login goes from about 35 KB (PSRAM on) to about 89 KB (PSRAM on and <code>dashUsePSRAM()</code>). It returns <code>false</code> and changes nothing when there's no PSRAM, so a sketch can call it on any ESP32. Things to know:</p>

- Memory taken before the call stays where it is, so call it before anything else.
- The rest of the sketch's allocations of 512 bytes or more go to PSRAM too. PSRAM is slower than internal RAM, and some buffers must be in internal RAM (for DMA, for example): allocate those with <code>heap_caps_malloc()</code> and <code>MALLOC_CAP_INTERNAL</code> or <code>MALLOC_CAP_DMA</code>.
- BLE, WiFi and the tasks' stacks stay in internal RAM.

<p><strong>If your board has no PSRAM</strong> (the ESP32-C3 and C6, original ESP32 boards with a WROOM module, and ESP32-S3 modules without it), use BLE with one other connection, TCP or MQTT, rather than all three, when the security features are on. BLE is the connection the <strong>Dash</strong> app uses to provision the WiFi and <strong>dash</strong> logins, so keep it. On an ESP32-S3 without PSRAM, BLE and MQTT with all the security features (device certificates included) keep about 7 KB free at the lowest, with the <strong>Dash</strong> app connected over BLE.</p>

<h3 id="toc_boards">Boards</h3>

<p>The ESP32 boards the library supports, and the size of the two largest examples with this release (1 KB = 1024 bytes; the default partition scheme leaves 1280 KB for the sketch):</p>

| Board | Connections | BLE | Partition scheme for the larger examples | DashIO_ESP32 flash / RAM | DashIO_ESP32_Secure flash / RAM |
|---|---|---|---|---|---|
| Original ESP32 | BLE, TCP, MQTT | NimBLE-Arduino library | Minimal SPIFFS (or Huge APP) | 1328 KB / 60 KB | 1327 KB / 61 KB |
| ESP32-S3 | BLE, TCP, MQTT | the core's own NimBLE | Default (97% and 99% full); Minimal SPIFFS for DashIO_ESP32_Certificates | 1246 KB / 51 KB | 1265 KB / 52 KB |
| ESP32-C3 | BLE, TCP, MQTT | the core's own NimBLE | Minimal SPIFFS | 1391 KB / 42 KB | 1409 KB / 43 KB |
| ESP32-C6 | BLE, TCP, MQTT | the core's own NimBLE | Minimal SPIFFS | 1536 KB / 47 KB | 1561 KB / 49 KB |
| ESP32-S2 | TCP, MQTT (no BLE) | none | Default | (uses BLE) | (uses BLE) |

Things to know:

- Every security feature in this guide (BLE and TCP session security, S2, encrypted passwords, the certificate check) is available on all of them, except the BLE ones on the ESP32-S2, which has no BLE.
- The ESP32-C3 has no <code>Serial2</code>, so <strong>DashioCommsKnobDial</strong> doesn't build for it. The temperature examples don't build for the ESP32-C6, because the OneWire library doesn't support it yet.
- The ESP32-H2 (BLE only, no WiFi) isn't supported in this release.
- On an ESP32-S3, C3 or C6 whose serial monitor is the chip's own USB port (<em>USB CDC On Boot</em> enabled), <code>Serial</code> waits for each message to be read. With the board plugged in to a computer but no serial monitor open, a sketch that prints a lot (such as the library's debug output for each message) can slow <code>loop()</code> until the app's messages time out. Add <code>Serial.setTxTimeoutMs(0);</code> after <code>Serial.begin()</code> so <code>Serial</code> drops what nobody reads. Boards with a separate USB-to-serial chip, like most original ESP32 boards, aren't affected.
- The security features share their code (the crypto library and its random-number generator), so together they cost less than the sum of each alone. A sketch with BLE, TCP, MQTT and provisioning grows by about 32 KB of flash and 800 bytes of RAM with all of them on (encrypted passwords, the certificate check, the server clock, and S2 on BLE and TCP). Its free heap with MQTT connected falls by about 3.5 KB, and the lowest it reaches while connecting by about 6 KB on an original ESP32 and 7.5 KB on an ESP32-S3 (to about 25 KB and 13 KB): leave room for that in a sketch that uses a lot of RAM.
- This release was tested on an original ESP32 and an ESP32-S3; the ESP32-C6 with an earlier build of it, before the session security features. The ESP32-C3 and ESP32-S2 builds are checked, but haven't been run.

<h3 id="toc_5">PlatformIO</h3>

**Please note: PlatformIO is no longer explicitly supported by Espressif and is now community maintained. Problems may occur!**

Using **Dash** with the **PlatformIO** IDE is easy.

1. Install the **Dash** libraries into your project. The easiest way to do this is to download the <a href="https://github.com/dashio-connect/arduino-dashio">**arduino-dashio**</a> and <a href="https://github.com/dashio-connect/arduino-dashioESP">**arduino-dashioESP**</a> libraries into the ***lib*** directory of your project.
2. Install the libraries listed above using the PlatformIO **Libraries** manager.
3. Edit the ***platformio.ini*** file for your project by adding ```lib_ldf_mode = deep``` to enable all the required files to be found and also add ```monitor_speed = 115200``` to set the required serial monitor speed.

Your finished ***platformio.ini*** file should look something like this (version numbers and *board* will differ):

```
[env:esp32thing_plus]
platform = espressif32
board = esp32thing_plus
framework = arduino
lib_deps = 
    h2zero/NimBLE-Arduino
    256dpi/MQTT
lib_ldf_mode = deep
monitor_speed = 115200
```

For an original ESP32, C3 or C6 (or an S3 with device certificates), also choose a partition scheme with more room for the app, for example ```board_build.partitions = min_spiffs.csv``` (see Partition Scheme above).


<h2 id="toc_6">Guide</h2>

<h3 id="toc_7">BLE Basics</h3>

<p>Lets start with a simple BLE connection.</p>

```
#include "DashioESP.h"

DashDevice dashDevice("ESP32_Type");
DashBLE    ble_con(&dashDevice, true);
DashWiFi   wifi; // For the device ID only: WiFi isn't started

void setup() {
    Serial.begin(115200);
    
    ble_con.begin();
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
}

void loop() {
    ble_con.run();
}
```

This is about the fewest number of lines of code necessary to get talking to the <strong>Dash</strong> app. There is a lot happening under the hood to make this work. After the <code>#include "DashioESP.h"</code> we create a device with the <em>device_type</em> as its only attribute.

We also create a BLE connection, with the newly created device being an attribute to the connection. The second attribute of the BLE connection enables the received and transmitted messages to be printed to the serial monitor to make debugging easier.

By default, only one BLE client can connect at a time. However, you can set the number of BLE connections in the third attribute as shown in the following example, which allows for up to 3 BLE clients to connect:

```
DashBLE    ble_con(&dashDevice, true, 3);
```

<p>In the <code>setup()</code> function we start the BLE connection with <code>ble_con.begin()</code>, then call the device setup function <code>dashDevice.setup(wifi.macAddress(), "Joe Name")</code> with two parameters that describe the device to the <strong>Dash</strong> app to allow it to uniquely identify and provide a name for each device.</p>

<p>The <em>device_ID</em> is the ESP32's WiFi MAC address, even in a sketch with only BLE: the <code>wifi</code> object is there just to read it, and WiFi isn't started. The WiFi MAC address is fixed in the chip, so a device keeps the same ID when you add TCP or MQTT later, as the rest of this guide and the examples do. (<code>ble_con.macAddress()</code>, the Bluetooth address, still works, but it's a different address: a device that used it gets a new ID if it changes to the WiFi MAC address.)</p>

<p>This device is discoverable by the <strong>Dash</strong> app. You can also discover your IoT device using a third party BLE scanner (e.g. "BlueCap" or "nRF Connect"). The BLE advertised name of your IoT device will be a concatenation of "DashIO_" and the <em>device_type</em>.</p>

<p>Setup the Arduino IDE serial monitor to 115200 baud and run the above code. Then run the <strong>Dash</strong> app on your mobile device and you will see connection "WHO" messages on the Arduino serial monitor as the Dash app detects and communicates with your IoT device.</p>

<p><img src="https://dashio.io/wp-content/uploads/2022/09/attention_44_yellow.png" width="20"> <strong>Troubleshooting:</strong>
Occasionally, the <strong>Dash</strong> app is unable to discover a BLE connection to the IoT device. If this occurs, try deleting the IoT device from the Bluetooth Settings of your phone or tablet.</p>

<p><img src="https://dashio.io/wp-content/uploads/2022/09/attention_44_yellow.png" width="20"> <strong>Troubleshooting:</strong>
On boards where the serial monitor uses the ESP32's own USB port (ESP32-S3, C3 and C6 with <strong>Tools → USB CDC On Boot: Enabled</strong>), the IoT device can become very slow, and BLE and MQTT can stall, after you close the serial monitor while the USB cable is still plugged in. Once the serial monitor has been used, the ESP32 thinks the computer is still reading. Each <code>Serial.print()</code> then waits for the computer to take the text, for up to about 2 seconds each time. Unplugging the USB cable and plugging it back in, or moving it to another USB port on the computer, clears it until the serial monitor is used again. To stop it happening at all, add these lines straight after <code>Serial.begin(115200);</code>:</p>

```
#if ARDUINO_USB_CDC_ON_BOOT
    Serial.setTxTimeoutMs(0);
#endif
```

<p>The ESP32 then drops serial text that the computer isn't taking, instead of waiting. The examples included with the library already do this. The <code>#if</code> leaves the line out on boards where the serial monitor uses a separate USB-to-UART chip. Those boards don't have this problem. The downside is that very long messages, such as the layout, may be cut short in the serial monitor. This only affects what you see in the serial monitor, not the messages sent to the <strong>Dash</strong> app.</p>

<p>Lets add Dial control messages that are sent to the <strong>Dash</strong> app every second. To do this we create a new task to provide a 1 second time tick and then send a Dial value message from the loop every second.</p>

```
#include "DashioESP.h"

DashDevice dashDevice("ESP32_Type");
DashBLE    ble_con(&dashDevice, true);
DashWiFi   wifi; // For the device ID only: WiFi isn't started

bool oneSecond = false; // Set by timer every second.

void oneSecondTimerTask(void *parameters) {
    for(;;) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
        oneSecond = true;
    }
}

void setup() {
    Serial.begin(115200);
    
    ble_con.begin();
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name

    // Setup 1 second timer task
    xTaskCreate(
        oneSecondTimerTask,
        "One Second",
        1024, // stack size
        NULL,
        1, // priority
        NULL // task handle
    );
}

void loop() {
    ble_con.run();

    if (oneSecond) { // Tasks to occur every second
        oneSecond = false;
        ble_con.sendMessage(dashDevice.getDialMessage("D01", int(random(0, 100))));
    }
}
```

<p>The line <code>dashDevice.getDialMessage("D01", int(random(0, 100)))</code> creates the message with two parameters. The first parameter is the <em>control_ID</em> which identifies the specific Dial control in the <strong>Dash</strong> app and the second parameter is simply the Dial value.</p>

<p>Once again, run the above code and the <strong>Dash</strong> app. This time, "DIAL" messages will be seen on the serial monitor every second.</p>

<p>The next step is to show the Dial values from the messages on a control on the <strong>Dash</strong> app.</p>

<p>In the <strong>Dash</strong> app, tap the <img src="https://dashio.io/wp-content/uploads/2026/07/iot_many_blue_44.png" width="20"> <strong>All Devices</strong> button, followed by the <img src="https://dashio.io/wp-content/uploads/2021/07/magnifying_glass_44_blue.png" width="20"> <strong>Find New Device</strong> button. Then select the <strong>BLE Scan</strong> option to show a list of new IoT devices that are BLE enabled. Your IoT device should be shown in the list. Select your device and from the next popup menu choose to <strong>Create Device View</strong>. This will create an empty **Device View** for your new IoT deivce. You can now add controls to the Device View:</p>

<h3 id="toc_8">Adding Controls to Dash App</h3>

Once you have discovered your IoT device in the **Dash** app and have a **Device View** available for editing, you can add controls to the **Device View**:

<ul>
<li><strong>Start Editing</strong>: Tap the <img src="https://dashio.io/wp-content/uploads/2021/07/pencil_44_blue.png" width="20"> <strong>Edit</strong> button (if not already in editing mode).</li>
<li><strong>Add Dial Control</strong>: Tap the <img src="https://dashio.io/wp-content/uploads/2021/07/add_44_blue.png" width="20"> <strong>Add Control</strong> button and select the Dial control from the list.</li>
<li><strong>Edit Controls</strong>: Tap the Dial control to select it. The <img src="https://dashio.io/wp-content/uploads/2021/07/spanner_44_button.png" width="20"> <strong>Control Settings Menu</strong> button will appear in the middle of the Control. The Control can then be dragged and resized (pinch). Tapping the <img src="https://dashio.io/wp-content/uploads/2021/07/spanner_44_button.png" width="20"> button allows you to edit the Control settings where you can setup the style, colors and other characteristics of your Control. Make sure the <em>Control_ID</em> is set to the same value that is used in the Dial messages (in this case it should be set to "D01").</li>
<li><strong>Quit editing</strong>: Tap the <img src="https://dashio.io/wp-content/uploads/2021/07/pencil_quit_44.png" width="20"> <strong>Edit</strong> button again.</li>
</ul>

<p>The Dial on the <strong>Dash</strong> app will now show the random Dial values as they arrive.</p>

<p>The next piece of the puzzle to consider is how your IoT device can receive data from the <strong>Dash</strong> app. Lets add a Knob and connect it to the Dial. </p>

<p>In the <strong>Dash</strong> app you will need to add a <strong>Knob</strong> control onto your <strong>Device View</strong>, next to your <strong>Dial</strong> control. Edit the <strong>Knob</strong> to make sure the <strong>Control ID</strong> of the Knob matches what you have used in your Knob messages (in this case it should be "KB01"), then quit edit mode.</p>

Continuing with the BLE example, in the Arduino code we need to respond to messages coming in from a Knob control that we just added to the <strong>Dash</strong> app. To make the changes to your IoT device we add a callback, <code>processIncomingMessage</code>, into the BLE connection with the <code>setCallback</code> function.

```
#include "DashioESP.h"

DashDevice dashDevice("ESP32_Type");
DashBLE    ble_con(&dashDevice, true);
DashWiFi   wifi; // For the device ID only: WiFi isn't started

void processIncomingMessage(MessageData * messageData) {
    switch (messageData->control) {
    case knob:
        if (messageData->idStr == "KB01") {
            String message = dashDevice.getDialMessage("D01", (int)messageData->payloadStr.toFloat());
            ble_con.sendMessage(message);
        }
        break;
    }
}

void setup() {
    Serial.begin(115200);
    
    ble_con.setCallback(&processIncomingMessage);
    ble_con.begin();
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
}

void loop() {
    ble_con.run();
}
```

<p>We obtain the Knob value from the message data payload that we receive in the <code>processIncomingMessage</code> function. We then create a Dial message with the value from the Knob and send this back to the <strong>Dash</strong> app. Remember to remove the timer and the associated Dial <code>ble_con.sendMessage</code> from the <code>loop()</code> function.</p>

<p>When you adjust the Knob on the <strong>Dash</strong> app, a message with the Knob value is sent your IoT device, which returns the Knob value into the Dial control, which you will see on the <strong>Dash</strong> app.</p>

<p>Finally, we should respond to the STATUS message from the <strong>Dash</strong> app. STATUS messages allows the IoT device to send initial conditions for each control to the <strong>Dash</strong> app as soon as a connection becomes active. Once again, we do this from the <code>processIncomingMessage</code> function and our complete code looks like this:</p>

```
#include "DashioESP.h"

DashDevice dashDevice("ESP32_Type");
DashBLE    ble_con(&dashDevice, true);
DashWiFi   wifi; // For the device ID only: WiFi isn't started

int dialValue = 0;

void processStatus(ConnectionType connectionType) {
    String message((char *)0);
    message.reserve(1024);

    message = dashDevice.getKnobMessage("KB01", dialValue);
    message += dashDevice.getDialMessage("D01", dialValue);

    ble_con.sendMessage(message);
}

void processIncomingMessage(MessageData * messageData) {
    switch (messageData->control) {
    case status:
        processStatus(messageData->connectionType);
        break;
    case knob:
        if (messageData->idStr == "KB01") {
            dialValue = messageData->payloadStr.toFloat();
            String message = dashDevice.getDialMessage("D01", dialValue);
            ble_con.sendMessage(message);
        }
        break;
    }
}

void setup() {
    Serial.begin(115200);
    
    ble_con.setCallback(&processIncomingMessage);
    ble_con.begin();
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
}

void loop() {
    ble_con.run();
}
```

If you would like to use a secure (encrypted and bonded) BLE connection, simply add a 6 digit numeric passkey (greater than 0) as a parameter to the BLE <code>begin</code>, for example:

```
ble_con.begin(654321);
```

The mobile device will then require you to enter the passkey when it first connects with BLE to the IoT device. Secure BLE connections on the ESP32 require significant resources and may not run simultaneously with other connections. For combining connections (e.g. BLE and MQTT), you should ideally include a push button on your IoT device to enable the user to switch to the BLE connection and the passkey should then be displayed on the IoT device for the user to enter on their mobile device.

<h3 id="toc_ble_sec">BLE Session Security</h3>

<p><strong>New in 1.5.0.</strong> Without security, any phone in range can connect to your IoT device over BLE, and what's sent, passwords included when you provision the device, can be read by anyone listening. Session security (S1) fixes both: the <strong>Dash</strong> app and the IoT device agree a key for each connection, the app sends passwords encrypted, and only an app that passes the key exchange can use the device. Call <code>setSecurity()</code> in <code>setup()</code>, before <code>begin()</code>:</p>

<div><pre><code class="language-none">ble_con.setCallback(&amp;processIncomingMessage);
ble_con.setSecurity(DASH_SEC_ENCRYPT_ONLY);
ble_con.begin();
</code></pre></div>

<p>Things to know:</p>

- It needs a <strong>Dash</strong> app with session security. The IoT device tells the app it uses it, so nothing needs setting up in the app.
- It replaces the passkey: with session security on, the app isn't asked for a passkey, even if <code>begin()</code> is given one. Keep the passkey only for apps without session security.
- If you turn session security on or off for a device the <strong>Dash</strong> app already knows, delete the device in the app and add it again.
- Messages from the IoT device to the app aren't encrypted; the app encrypts what it sends that must stay secret.
- It adds about 14 KB of flash and 600 bytes of RAM, and only to sketches that call <code>setSecurity()</code>, plus about 300 bytes of RAM for each BLE connection allowed. The security features share their code, so each one after the first costs less: see <a href="#toc_boards">Boards</a>.
- With <code>DASH_SEC_ENCRYPT_AND_KEY</code> the key exchange uses a key made for this device instead of the built-in one, so only apps on the owner's Dash account can connect: see <a href="#toc_s2">Per-Device Keys (S2)</a>.
- Without session security, <code>begin()</code> prints a warning in the serial monitor: see <a href="#toc_sec_warnings">Security Warnings</a>. Call <code>setSecurity()</code> before <code>begin()</code>, or the warning is printed anyway.
- ESP32 only.

<p>The <strong>DashIO_ESP32_Secure</strong> example turns this on, with the other security features.</p>

<h3 id="toc_ble_button">BLE Button Enable</h3>

<p><strong>New in 1.5.0.</strong> BLE lets anyone nearby find the device. With BLE Button Enable on, BLE stays off until someone presses a button on the device, then stays on long enough to connect. It's a setting in the <strong>Dash</strong> app's provisioning menu: the layout's provisioning setup must offer <strong>BBE</strong>. To give the device the button, call <code>enableButton()</code> in <code>setup()</code>, before <code>begin()</code>:</p>

<div><pre><code class="language-none">ble_con.enableButton(0); // The BOOT button: GPIO 0 on most ESP32 boards
ble_con.begin();
</code></pre></div>

<p>While BLE Button Enable is on:</p>

- BLE is off (the device doesn't advertise) until the button is pressed.
- A press turns BLE on for 30 seconds, and keeps it on until 30 seconds after the last phone disconnects.
- A press while BLE is on turns it off, and disconnects any phone.

<p>While it's off, BLE is always on, as without <code>enableButton()</code>, and the button does nothing.</p>

<p>The setting is saved, so it lasts through a restart. A factory reset sets it back to its default. Turned on from the app over BLE, it applies once the phone disconnects: BLE goes off 30 seconds later.</p>

<p>The full call is <code>enableButton(pin, defaultOn, timeoutS, holdToFactoryReset)</code>:</p>

- <code>pin</code>: a button between the pin and ground. The library reads it in <code>run()</code>, with the pin's pull-up, and debounces it. A press counts when the button is released. Use <code>-1</code> for a button the library doesn't read (a touch pad, a button on an I/O expander, a button with other jobs too), and call <code>ble_con.buttonPressed()</code> once for each press.
- <code>defaultOn</code> (<code>false</code>): the setting until the app first sets it, and after a factory reset.
- <code>timeoutS</code> (<code>30</code>): how long BLE stays on, in seconds.
- <code>holdToFactoryReset</code> (<code>false</code>): holding the button for 10 seconds calls <code>dashFactoryReset()</code> (see <a href="#toc_prov_reset">Reset and Factory Reset</a>).

<p>The app's setting reaches the library through <code>dashProvision.processMessage()</code> (see <a href="#toc_prov_menu">The Provisioning Menu</a>), so the sketch needs provisioning. <code>ble_con.isOn()</code> tells you whether BLE is on now, for example to light an LED. The serial monitor shows each change (<code>BLE on for 30 s</code>, <code>BLE off until the button is pressed</code>).</p>

<p>On most ESP32 boards GPIO 0 is also wired to the USB serial chip, and a serial monitor that drives DTR holds it low. With <code>holdToFactoryReset</code> on, that looks like a held button: use another pin, or a serial monitor that leaves DTR alone.</p>

<p>It adds about 3 KB of flash (on the original ESP32, about 5.8 KB in a sketch that doesn't already use <code>pinMode()</code>), and only to sketches that call <code>enableButton()</code>.</p>

<h3 id="toc_9">TCP Basics</h3>

<p>Lets have a look at a TCP connection. For this we also need WiFi so it is slightly more complicated than BLE.</p>

```
#include "DashioESP.h"

char WIFI_SSID[] = "yourWiFiSSID";
char WIFI_PASSWORD[] = "yourWiFiPassword";

DashDevice dashDevice("ESP32_Type");
DashTCP    tcp_con(&dashDevice, true);
DashWiFi   wifi;

void setup() {
    Serial.begin(115200);
    delay(1000);
    
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
    wifi.attachConnection(&tcp_con);
    wifi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void loop() {
    wifi.run();
}
```

Similar to the BLE example above, we create a device and a TCP connection with ```DashTCP    tcp_con(&dashDevice, true);``` , with the device being an attribute to the connection. The second attribute of the TCP connection enables the received and transmitted messages to be printed to the serial monitor to make debugging easier.

By default, TCP port 5650 is used and only one TCP client can connect at a time. These values can be changed when initialising the TCP connection as follows:

```
DashTCP    tcp_con(&dashDevice, true, 5650, 3);
```

The third attribute specifies the port (5650 in this example) and the fourth is the number of TCP clients allowed (3 in this case). Increasing the number of TCP clients affects memory usage and the maximum value will depend on the capabilities of the processor you are using and how much memory your code uses.

Each Dash app that connects over TCP takes one client, including one on another phone or the Dash app on a computer. When every client is taken, a new connection is refused, so that app can't connect over TCP. With message printing on, the serial monitor shows *TCP connection refused: no free client slot*. The **DashIO_ESP32** example allows 2 TCP clients.

<p>In the <code>setup()</code> function we call the device setup with <code>dashDevice.setup(wifi.macAddress(), "Joe Name");</code> The two parameters describe the device to the <strong>Dash</strong> app to allow it uniquely identify each device. The wifi object supplies the <em>mac</em> to the device, to be used as a unique <em>device_ID</em>.</p>

<p>We then attach the TCP connection to the <code>wifi</code> with <code>wifi.attachConnection(&amp;tcp_con);</code> This enables the <code>wifi</code> object to manage the TCP connection from here on in.</p>

<p>We start the WiFi <code>wifi.begin(WIFI_SSID, WIFI_PASSWORD);</code> with the WiFi SSID and password. This starts the wifi and TCP connection and sets up the the mDNS (also called Bonjour or Zeroconf) to make the device discoverable on the <strong>Dash</strong> app.</p>

<p><code>wifi.run();</code> is used to regularly check that the WiFi is connected and manage the attached connection.</p>

<p>This device is discoverable by the <strong>Dash</strong> app. You can also discover your IoT device using a third party Bonjour/Zeroconf discovery tool. The mDNS service will be "_DashIO._tcp." and individual IoT devices on this service are identified by their mac address (<em>device_ID</em>).</p>

<p>In the code above, make sure you replace <strong>yourWiFiSSID</strong> with your WiFi SSID and <strong>yourWiFiPassword</strong> with your WiFi password. Setup the Arduino IDE serial monitor with 115200 baud and run the code. You will see messages on the Arduino serial monitor, and after a few attempts, your IoT device should connect to your WiFi and start the mDNS service. Then run the <strong>Dash</strong> app on your mobile device and you will see connection "WHO" messages on the Arduino serial monitor.</p>

<p>Message processing for a TCP connection is done exactly the same way as for the BLE connection, by adding the <code>processIncomingMessage</code> callback into the TCP connection during <code>setup</code> function. Our finished code, with Dial and Knob added is:</p>

```
#include "DashioESP.h"

char WIFI_SSID[] = "yourWiFiSSID";
char WIFI_PASSWORD[] = "yourWiFiPassword";

DashDevice dashDevice("ESP32_Type");
DashTCP    tcp_con(&dashDevice, true);
DashWiFi   wifi;

int dialValue = 0;

void processStatus(ConnectionType connectionType) {
    String message((char *)0);
    message.reserve(1024);

    message = dashDevice.getKnobMessage("KB01", dialValue);
    message += dashDevice.getDialMessage("D01", dialValue);

    tcp_con.sendMessage(message);
}

void processIncomingMessage(MessageData *messageData) {
    switch (messageData->control) {
    case status:
        processStatus(messageData->connectionType);
        break;
    case knob:
        if (messageData->idStr == "KB01") {
            dialValue = messageData->payloadStr.toFloat();
            String message = dashDevice.getDialMessage("D01", dialValue);
            tcp_con.sendMessage(message);
        }
        break;
    }
}

void setup() {
    Serial.begin(115200);
    delay(1000);
    
    tcp_con.setCallback(&processIncomingMessage);
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
    wifi.attachConnection(&tcp_con);
    wifi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void loop() {
    wifi.run();
}
```

<p>Run the <strong>Dash</strong> app once more. Tap the <img src="https://dashio.io/wp-content/uploads/2026/07/iot_many_blue_44.png" width="20"> <strong>All Devices</strong> button, followed by the <img src="https://dashio.io/wp-content/uploads/2021/07/magnifying_glass_44_blue.png" width="20"> <strong>Find New Device</strong> button. Then select the <strong>TCP Discovery</strong> option to show a list of new IoT devices that are mDNS enabled. Your device will be shown (named "Joe Name"). Select your IoT device.</p>

<p><img src="https://dashio.io/wp-content/uploads/2022/09/attention_44_yellow.png" width="20"> <strong>Troubleshooting:</strong> The <em>mac</em> that is provided by the WiFi peripheral in the ESP32 is not the same as the <em>mac</em> provided by the BLE peripheral. Therefore, when you select your new TCP connection it will create a new Device. You will need to edit the Device View that you created in the BLE example to be associated with your new device.</p>

For the next step, you will need to setup your **Dash** app with Dial and Knob controls, as described in the section above **Adding Controls to Dash App**.

<p>When you adjust the Knob on the <strong>Dash</strong> app, a message with the Knob value is sent your IoT device, which returns the Knob value into the Dial control, which you will see on the <strong>Dash</strong> app.</p>

<h3 id="toc_tcp_sec">TCP Session Security</h3>

<p><strong>New in 1.5.0.</strong> Without security, anything on your local network can connect to your IoT device over TCP and read or send its messages. TCP session security uses the same key exchange as BLE session security, and after it every message is encrypted, both ways. Before it, the IoT device answers only WHO. Call <code>setSecurity()</code> in <code>setup()</code>, before <code>wifi.begin()</code>:</p>

<div><pre><code class="language-none">tcp_con.setCallback(&amp;processIncomingMessage);
tcp_con.setSecurity(DASH_SEC_ENCRYPT_ONLY);
wifi.attachConnection(&amp;tcp_con);
</code></pre></div>

<p>Things to know:</p>

- It needs a <strong>Dash</strong> app with TCP security. As with BLE, the IoT device tells the app, so nothing needs setting up in the app. If you turn it on or off for a device the app already knows, delete the device in the app and add it again.
- A plain TCP tool (for example <code>nc</code>) gets only WHO answered.
- Each TCP client has its own keys, so <code>maxTCPclients</code> clients can be connected at once, as before.
- Only one <code>DashTCP</code> in a sketch can have security.
- It adds about 17 KB of flash and 600 bytes of RAM, or about 6.5 KB of flash with BLE session security also on (they share their code), only to sketches that call <code>setSecurity()</code>, plus about 300 bytes of RAM for each TCP client allowed.
- With <code>DASH_SEC_ENCRYPT_AND_KEY</code> the key exchange uses a key made for this device: see <a href="#toc_s2">Per-Device Keys (S2)</a>.
- Without TCP security, a warning is printed in the serial monitor when the WiFi first connects: see <a href="#toc_sec_warnings">Security Warnings</a>.
- ESP32 only. The ESP8266's TCP works as before.

<p>The <strong>DashIO_ESP32_Secure</strong> example turns this on, with the other security features.</p>

<h3 id="toc_10">MQTT Basics</h3>

<p>Lastly, lets look at a MQTT connection. We also need the WiFi for MQTT.</p>

```
#include "DashioESP.h"

// WiFi
char WIFI_SSID[] = "yourWiFiSSID";
char WIFI_PASSWORD[] = "yourWiFiPassword";

// MQTT
char MQTT_USER[] = "yourMQTTuserName";
char MQTT_PASSWORD[] = "yourMQTTpassword";

DashDevice dashDevice("ESP32_Type");
DashMQTT   mqtt_con(&dashDevice, true, true);
DashWiFi   wifi;

void setup() {
    Serial.begin(115200);

    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
    mqtt_con.setup(MQTT_USER, MQTT_PASSWORD);
    wifi.attachConnection(&mqtt_con);
    wifi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void loop() {
    wifi.run();
}
```

<p>Once again we create a device and this time a MQTT connection, with the device being an attribute to the connection. The second attribute of the MQTT connection enables a push notification to be sent to your mobile phone when the IoT device reboots (<strong>dash</strong> MQTT broker only). The final attribute enables the received and transmitted messages to be printed to the serial monitor for easy debugging.</p>

<p>In the <code>setup()</code> function we setup the device with two parameters. These parameters describe the device to the <strong>Dash</strong> app to allow it uniquely identify each device. The wifi object supplies the mac address to the device, to be used as a unique <em>device_ID</em>.</p>

<p>For MQTT connections, the device must be setup before we begin the wifi.</p>

<p>The MQTT connection setup requires the MQTT broker <em>username</em> and <em>password</em>, supplied in the <code>mqtt_con.setup(MQTT_USER, MQTT_PASSWORD);</code> method.</p>

<p>We then attach the MQTT connection to the <code>wifi</code> with <code>wifi.attachConnection(&mqtt_con);</code>. This enables to <code>wifi</code> object to manage the MQTT connection from here on in.</p>

<p>Finally, we start the WiFi with <code>wifi.begin(WIFI_SSID, WIFI_PASSWORD);</code>, including parameters for the SSID and password.</p>

<p><code>wifi.run();</code> is used to regularly check that the WiFi is connected and to manage the attached connection. </p>

<p>This device is discoverable by the <strong>Dash</strong> app.</p>

<p>In the code above, make sure you replace <strong>yourWiFiSSID</strong> with your WiFi SSID, <strong>yourWiFiPassword</strong> with your WiFi password, <strong>yourMQTTuserName</strong> with your <strong>dash</strong> account username and <strong>yourMQTTpassword</strong> with your <strong>dash</strong> account password. Setup the Arduino IDE serial monitor with 115200 baud and run the code. You will see messages on the Arduino serial monitor, and after a few attempts, your IoT device should connect to your WiFi and then connect to the <strong>dash</strong> MQTT server.</p>

<p>Message processing for a MQTT connection is done exactly the same way as for the BLE connection, by adding the <code>processIncomingMessage</code> callback into the MQTT connection during the <code>setup()</code> function. Our finished code, with Dial and Knob added is:</p>

```
#include "DashioESP.h"

// WiFi
char WIFI_SSID[] = "yourWiFiSSID";
char WIFI_PASSWORD[] = "yourWiFiPassword";

// MQTT
char MQTT_USER[] = "yourMQTTuserName";
char MQTT_PASSWORD[] = "yourMQTTpassword";

DashDevice dashDevice("ESP32_Type");
DashMQTT   mqtt_con(&dashDevice, true, true);
DashWiFi   wifi;

int dialValue = 0;

void processStatus(ConnectionType connectionType) {
    String message((char *)0);
    message.reserve(1024);

    message = dashDevice.getKnobMessage("KB01", dialValue);
    message += dashDevice.getDialMessage("D01", dialValue);

    mqtt_con.sendMessage(message);
}

void processIncomingMessage(MessageData *messageData) {
    switch (messageData->control) {
    case status:
        processStatus(messageData->connectionType);
        break;
    case knob:
        if (messageData->idStr == "KB01") {
            dialValue = messageData->payloadStr.toFloat();
            String message = dashDevice.getDialMessage("D01", dialValue);
            mqtt_con.sendMessage(message);
        }
        break;
    }
}

void setup() {
    Serial.begin(115200);

    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name
    mqtt_con.enableCertCheck(); // Check the dash server's certificate (see below)
    mqtt_con.setup(MQTT_USER, MQTT_PASSWORD);
    mqtt_con.setCallback(&processIncomingMessage);
    wifi.attachConnection(&mqtt_con);
    wifi.begin(WIFI_SSID, WIFI_PASSWORD);
}

void loop() {
    wifi.run();
}
```

<p>Run the <strong>Dash</strong> app once more. Tap the <img src="https://dashio.io/wp-content/uploads/2026/07/iot_many_blue_44.png" width="20"> <strong>All Devices</strong> button, followed by the <img src="https://dashio.io/wp-content/uploads/2021/07/magnifying_glass_44_blue.png" width="20"> <strong>Find New Devices</strong> button. Then select the <strong>My Devices On Dash</strong> option to show a list of new IoT devices that have announced themselves to the <strong>dash</strong> server. Your device will be shown (named "Joe Name"). Select your IoT device to add the MQTT connection to your existing IoT device with the TCP connection.</p>

For the next step, you will need to setup your **Dash** app with Dial and Knob controls, as described in the section above **Adding Controls to Dash App**.

<p>When you adjust the Knob on the <strong>Dash</strong> app, a message with the Knob value is sent your IoT device, which returns the Knob value into the Dial control, which you will see on the <strong>Dash</strong> app.</p>

<p>For MQTT connections operating through the <strong>dash</strong> MQTT broker, a service is available for sending alarms (push notifications) to your mobile device. These are handy for sending messages or alarms to the user when they are not currently using the <strong>Dash</strong> app. To send an alarm, simply call the <code>sendMessage</code> method with two attrbutes; the first being any message String and the second having <strong>alarm_topic</strong> specified.</p>

<div><pre><code class="language-none">mqtt_con.sendMessage("message", alarm_topic);</code></pre></div>

<p>An alarm sent while the MQTT connection is down (no WiFi, or the server out of reach) isn't lost. The device holds up to 4, dropping the oldest when a fifth comes, and sends them as soon as it has logged in again, after its <code>WHO</code>. It also tries to connect straight away rather than waiting for the next retry. Held alarms are kept in RAM, so a restart loses them. <code>sendAlarmMessage()</code> works the same way.</p>

<h3 id="toc_mqtt_cert">Checking the Server's Certificate</h3>

<p><strong>New in 1.5.0.</strong> The MQTT connection is encrypted (TLS), but unless you ask, the IoT device doesn't check that it's talking to the real <strong>dash</strong> server. Call <code>enableCertCheck()</code> in <code>setup()</code>, before <code>wifi.begin()</code>, and your Dash username and password only go to the real server:</p>

<div><pre><code class="language-none">mqtt_con.enableCertCheck();
</code></pre></div>

<p>Things to know:</p>

- The server's certificate is checked against ISRG Root X1 (Let's Encrypt), which is built into the library. It adds about 2 KB of flash, and only to sketches that call <code>enableCertCheck()</code>.
- It works before the clock is set: the certificate's dates aren't checked.
- If you point <code>mqttHost</code> at your own MQTT broker, its certificate must also come from Let's Encrypt, or the connection fails. Leave <code>enableCertCheck()</code> out for other brokers.
- ESP32 only. The ESP8266 connects as before.

<p>Without <code>enableCertCheck()</code>, the IoT device connects as in earlier versions, and prints this warning in the serial monitor once after it starts:</p>

<div><pre><code class="language-none">DashIO: the MQTT server's certificate isn't checked. Call mqtt_con.enableCertCheck() to check it (see the guide)
</code></pre></div>

<p>If your sketch runs without the check on purpose (for example, with a test broker), turn the warning off: see <a href="#toc_sec_warnings">Security Warnings</a>.</p>

<h3 id="toc_dev_cert">Device Certificates</h3>

<p><strong>New in 1.5.0.</strong> Normally the IoT device logs in to the <strong>Dash</strong> server with your Dash username and password, kept on the device. With a certificate, it logs in with an identity of its own instead, and your password is erased from it. A lost, sold or opened device then holds no account password, and you can cut off that one device by revoking its certificate, without changing your password. Call <code>enableCertificates()</code> in <code>setup()</code>, after <code>dashProvision.load()</code> and before <code>wifi.begin()</code>:</p>

<div><pre><code class="language-none">mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
mqtt_con.enableCertificates(dashProvision);
</code></pre></div>

<p>Then the library does the rest:</p>

1. The first login is with your Dash username and password, as before.
2. The IoT device makes a key (an ECC P-256 key: about 0.3 s on an original ESP32) and asks the server to sign a certificate for it. The server signs it at once if the device is on your account.
3. The IoT device logs in again with its certificate, on port 8885. Once that works, it erases the Dash password from its flash and memory, and from then on logs in only with the certificate.
4. Certificates last 5 years. In the last year the IoT device asks for a new one, for a new key, at most once a day. If the server refuses the new one, the device goes back to the old one.

<p>The serial monitor shows each step (<code>Certificate: asking the Dash server for one</code>, <code>Certificate login works: the Dash password is erased</code>). The example <strong>DashIO_ESP32_Certificates</strong> shows it with BLE provisioning.</p>

<p>Things to know:</p>

- A new Dash login from the <strong>Dash</strong> app (provisioning) starts again: the key and certificate are deleted, the device logs in with the new password, and gets a certificate for a new key. A factory reset (<code>dashFactoryReset()</code>, see <a href="#toc_prov_reset">Reset and Factory Reset</a>) erases them too.
- The key and certificate are kept in the ESP32's flash, encrypted under the device's own random key (the same one <a href="#toc_prov_encrypt">Keeping the Passwords Encrypted</a> uses), whether or not the sketch calls <code>enableEncryption()</code>. That stops casual reads of the flash, not a full copy of it: only the ESP32's flash encryption stops that.
- The server is always checked: the password login against ISRG Root X1 (as <a href="#toc_mqtt_cert">Checking the Server's Certificate</a>) and the certificate login against the DashIO Server CA, built in. <code>enableCertificates()</code> also sets the clock from the server at each login (as <a href="#toc_mqtt_clock">Setting the Clock from the Dash Server</a>), to know when to renew. You don't need to call either yourself.
- If a new certificate can't log in, the device uses the password for an hour, then tries again. Once the certificate has worked, the device never goes back to the password: if the server refuses it (it was revoked, or has expired), the device keeps trying, waiting longer each time up to an hour, and after 3 tries the serial monitor says so. Send the Dash login from the app again to give it a new certificate.
- The server refuses to sign a certificate (<code>Certificate: the Dash server didn't sign the request (410)</code>) when the device isn't on the account it logs in with, or its device ID is on more than one account. Remove it from the other accounts, then restart the device.
- If your sketch has the Dash password written into it (<code>mqtt_con.setup(MQTT_USER, MQTT_PASSWORD)</code>), call <code>enableCertificates()</code> without <code>dashProvision</code>. The certificate works the same, and the password is never used once it has, but it can't be erased from the firmware, and a warning says so. Use provisioning for the Dash login to have it erased.
- Only for the <strong>Dash</strong> server: with <code>mqttHost</code> set to another broker, the device logs in with the password, and the serial monitor says so. One <code>DashMQTT</code> in a sketch can use certificates.
- The <strong>Dash</strong> app can read the device's certificate state over any connection (BLE, TCP or MQTT). Setting up a certificate from the app isn't supported yet: the device asks the server itself.
- It adds about 36 KB of flash (the key and certificate code), and only to sketches that call <code>enableCertificates()</code>. That takes a sketch with BLE and MQTT past the default partition scheme on an ESP32-S3 as well: choose Minimal SPIFFS (see <a href="#toc_partition">Partition Scheme</a>). The incoming message buffer is raised to 1536 bytes (see <a href="#toc_mqtt_buffer">MQTT Incoming Message Buffer</a>) to take the server's certificate, so the free heap with MQTT connected is about 1 KB lower; the login on 8885 needs no more heap than the password login (tested on an original ESP32).
- ESP32 only. The ESP8266 logs in with the password, as before.

<p>Without <code>enableCertificates()</code>, the IoT device logs in with your password as in earlier versions, and prints this warning in the serial monitor once after it starts:</p>

<div><pre><code class="language-none">DashIO: the Dash server login uses your password. Call mqtt_con.enableCertificates(dashProvision) to log in with a certificate instead (see the guide)
</code></pre></div>

<h3 id="toc_mqtt_buffer">MQTT Incoming Message Buffer</h3>

<p>Incoming MQTT messages are held in a buffer until they are processed. It defaults to 512 bytes, which is enough for normal control messages. If your IoT device receives large messages, or several messages that arrive close together, you can make the buffer bigger by setting <code>DashMQTT::incomingBufferSize</code> in <code>setup()</code>, before the WiFi connects:</p>

<div><pre><code class="language-none">DashMQTT::incomingBufferSize = 2048;
mqtt_con.setup(MQTT_USER, MQTT_PASSWORD);
mqtt_con.setCallback(&amp;processIncomingMessage);
wifi.attachConnection(&amp;mqtt_con);
wifi.begin(WIFI_SSID, WIFI_PASSWORD);
</code></pre></div>

<p>Things to know:</p>

- You don't call the MQTT connection's <code>begin()</code> yourself. The <code>wifi</code> object calls it each time the WiFi connects, and this is when the new size is applied. Set <code>incomingBufferSize</code> before then. A change made later takes effect the next time the WiFi reconnects, and any messages waiting in the buffer at that moment are discarded.
- The size can't be set below 512 bytes. A smaller value is raised to 512.
- <code>incomingBufferSize</code> is shared by all MQTT connections and only affects MQTT. The BLE buffer stays at 512 bytes.
- The buffer is allocated from the heap. If there isn't enough memory, the previous buffer stays in use.
- The size of the MQTT client's own packet buffer is fixed at 2048 bytes, so a single incoming message larger than that can't be received, whatever the incoming buffer size.

<h3 id="toc_mqtt_clock">Setting the Clock from the Dash Server</h3>

<p>Event Logs and Time Graphs need accurate UTC time stamps. A device with an MQTT connection can get the time from the <strong>dash</strong> server, as the <strong>DashIO_ESP32</strong> example does. A device without one can use NTP instead: call <code>configTime(0, 0, "pool.ntp.org");</code> once WiFi is connected.</p>

<p><strong>New in 1.5.0.</strong> Call <code>enableServerClock()</code> in <code>setup()</code>, before <code>wifi.begin()</code>:</p>

<div><pre><code class="language-none">mqtt_con.enableServerClock();
</code></pre></div>

<p>Each time the MQTT connection is made, the library asks the <strong>dash</strong> server for the time and sets the ESP32's clock to the UTC time it sends back. The ESP32 forgets the time when it resets, so asking at each connection keeps the clock set. Once the clock is set, <code>time()</code> and <code>getLocalTime()</code> return the correct UTC time, as used by <code>getUTCtime()</code> in the <strong>DashIO_ESP32</strong> example. The clock message still arrives in your incoming message callback as <code>dashClock</code>, in case your sketch wants to know when the clock was set.</p>

<p>Before 1.5.0, or to handle the clock yourself, leave out <code>enableServerClock()</code>. Send a clock request to the server in a status callback once the MQTT connection is made. The server replies with a clock message holding the Unix time (whole seconds since 1 January 1970, UTC), which arrives in the incoming message callback as <code>dashClock</code>:</p>

<div><pre><code class="language-none">#include &lt;sys/time.h&gt;

void processDateTime(MessageData *messageData) {
    time_t epoch = messageData-&gt;payloadStr.toInt(); // Unix time in seconds, UTC
    if (epoch &gt; 0) {
        struct timeval tv = {}; // Zero initialised, so tv_usec is 0
        tv.tv_sec = epoch;
        settimeofday(&amp;tv, NULL);
    }
}

void processIncomingMessage(MessageData *messageData) {
    switch (messageData-&gt;control) {
    case dashClock:
        processDateTime(messageData);
        break;
    // other controls...
    }
}

void onStatusCallback(StatusCode statusCode) {
    if (statusCode == mqttConnected) {
        mqtt_con.sendMessage(dashDevice.getClockMessage(), announce_topic);
    }
}
</code></pre></div>

<p>Register the status callback in <code>setup()</code> with <code>dashDevice.setStatusCallback(&amp;onStatusCallback);</code>.</p>

<p><strong>Always initialise the <code>struct timeval</code>.</strong> The microseconds field <code>tv_usec</code> is added to the clock without any checking, so an uninitialised structure can leave the clock wrong by many minutes.</p>

<h3 id="toc_mqtt_layout">Sending the Layout to the Dash Server (Store and Forward)</h3>

<p>A store and forward device connects to the <strong>Dash</strong> server now and then, and the server holds messages for it while it's away. So that the <strong>Dash</strong> app can show the device while it's offline, the server asks the device for its layout (see <a href="#toc_12">Layout Configuration</a>) when it doesn't have a copy. Store and forward is on for a device when its layout's provisioning setup includes <strong>SAF</strong> (set when you export the layout from the <strong>Dash</strong> app) and "Message Store &amp; Forward" is turned on for the device in your Dash account.</p>

<p>The library answers the server by itself. Without anything more, it sends the layout in one MQTT message, which takes a layout of up to about 1890 characters. A bigger one isn't sent, and the serial monitor says:</p>

<div><pre><code class="language-none">Layout is 2836 bytes, over the 1887 bytes that can be sent to the Dash server: not sent. Call mqtt_con.enableLayoutUpload() to send it in pieces (see the guide)
</code></pre></div>

<p><strong>New in 1.5.0.</strong> Call <code>enableLayoutUpload()</code> in <code>setup()</code>, before <code>wifi.begin()</code>, and the layout goes to the server in pieces of 1000 characters, each one checked and acknowledged by the server, so a layout of any size gets there:</p>

<div><pre><code class="language-none">mqtt_con.enableLayoutUpload();
</code></pre></div>

<p>Things to know:</p>

- The server asks only when it has no copy of this layout, and it keeps a copy for each layout (by the hash that <code>WHO</code> sends). So it asks once, and again only after the layout changes.
- A piece the server doesn't acknowledge within 4 seconds, or reports as damaged, is sent again, up to 3 times. If it still doesn't get through, the upload stops, and the server asks again the next time the device connects.
- The serial monitor shows <code>Layout sent to the Dash server</code> when it's done.
- It adds about 2.4 KB of flash, and only to sketches that call <code>enableLayoutUpload()</code>.
- ESP32 only.

<h3 id="toc_saf">Store and Forward</h3>

<p><strong>New in 1.5.0.</strong> A device that's only on the <strong>Dash</strong> server now and then (to save power, or over a costly connection) can still be controlled from the app while it's away: the server holds the app's commands, sends them when the device next connects, and keeps the device's last states for the app to show. The library can do its side for you:</p>

<div><pre><code class="language-none">mqtt_con.enableStoreAndForward(); // In setup(), before wifi.begin()
</code></pre></div>

<p>At each login the device asks the server to hold its commands. The server then sends the held commands (as ordinary messages to your incoming message callback), followed by <code>SAF END</code>. When they're done, the status callback gets <code>safEnded</code>:</p>

<div><pre><code class="language-none">void onStatus(StatusCode statusCode) {
    if (statusCode == safEnded) {
        // Every held command has been to processIncomingMessage(): send the states, so the server keeps them
        mqtt_con.sendMessage(dashDevice.getPackageMessages(allStates()));
        // A device that connects now and then can go off the server after this
    }
}

void setup() {
    ...
    dashDevice.setStatusCallback(&amp;onStatus);
    mqtt_con.enableStoreAndForward();
    ...
}
</code></pre></div>

<p>Here <code>allStates()</code> is your own function that returns every control's message, as the <code>STATUS</code> reply does (see <a href="#toc_pkg">Sending Many Controls at Once</a>).</p>

<p>Things to know:</p>

- The layout must offer store and forward: <strong>SAF</strong> in its provisioning setup, set when you export it from the <strong>Dash</strong> app. "Message Store &amp; Forward" for the device in your Dash account, once used, decides whether it's on.
- The server remembers the request, so it takes effect from the next login. When no <code>SAF END</code> comes within 5 seconds (that first login, store and forward switched off for the device, an older server), <code>safEnded</code> comes anyway, and the serial monitor says so.
- Reply to each held command as usual (for a knob, send its new value), so the app and the server learn the new state.
- The server deletes the commands as it sends them, so disconnect only after <code>safEnded</code>.
- It includes <code>enableLayoutUpload()</code> (above). When the server asks for the layout, <code>safEnded</code> waits until the layout has been sent, so disconnecting on it doesn't cut the upload off.
- <code>SAF END</code> still reaches your incoming message callback, as before.
- It adds about 3.3 KB of flash (the layout upload included), and only to sketches that call <code>enableStoreAndForward()</code>. ESP32 only.

<h3 id="toc_pkg">Sending Many Controls at Once</h3>

<p><strong>New in 1.5.0.</strong> A <code>STATUS</code> reply with many controls is many messages, and over MQTT each one can be a publish of its own. <code>getPackageMessages()</code> packs them into a few <code>PKG</code> messages (at most 1400 characters each) that the <strong>Dash</strong> app unpacks:</p>

<div><pre><code class="language-none">String message = dashDevice.getKnobMessage("K01", knobValue);
message += dashDevice.getTextBoxMessage("T01", String(temperature));
message += dashDevice.getButtonMessage("B01", buttonOn);
mqtt_con.sendMessage(dashDevice.getPackageMessages(message));
</code></pre></div>

<p>It works on any connection, BLE and TCP too. Build the string as you would send it, one control's message after another, and send the result to the connection that asked. With no messages, it returns one empty <code>PKG</code>, so a <code>STATUS</code> request still gets a reply.</p>

<h3 id="toc_debug_log">The Dash App's Debug Log</h3>

<p><strong>New in 1.5.0.</strong> The <strong>Dash</strong> app has a log for each device, for its developer: in the app, open the device's menu (the button at the top right), then <strong>Developer</strong>, then <strong>View Log</strong>. <code>getDebugLogMessage()</code> makes a line for it, so you can see what a device is doing from your phone, without a serial cable:</p>

<div><pre><code class="language-none">mqtt_con.sendMessage(dashDevice.getDebugLogMessage("Sensor read failed", "red"));
ble_con.sendMessage(dashDevice.getDebugLogMessage("Knob turned to " + String(knobValue)));
</code></pre></div>

<p>Send it as any message, to any connection. The log isn't a control in your layout: it's a Text Box the app keeps itself, <code>DASH_DBG</code>. The colour is optional, by name as for other controls. Tabs and newlines in the text become spaces. Lines aren't kept: one sent while no app is watching is lost. Like <code>getPackageMessages()</code>, it's in the shared Dashio library, so it works on any board.</p>

<h3 id="toc_status">Status Events</h3>

<p>The status callback tells your sketch what the library is doing. Register it in <code>setup()</code> with <code>dashDevice.setStatusCallback(&amp;onStatus);</code>. It's called on the loop task, from the connections' <code>run()</code>, so it can call any of the library's functions:</p>

<div><pre><code class="language-none">void onStatus(StatusCode statusCode) {
    switch (statusCode) {
    case mqttConnected:
        // ...
        break;
    case mqttLoginRefused:
        // The Dash login is wrong: ask for a new one
        break;
    default:
        break;
    }
}</code></pre></div>

| Status | When |
|---|---|
| <code>wifiConnected</code> | WiFi has connected (has an IP address) |
| <code>wifiDisconnected</code> | WiFi has dropped: once for each drop. Also, if WiFi never connected, just before the library restarts the device (<code>connectTimeoutS</code>). <strong>Changed in 1.5.0</strong>: before, only before the restart |
| <code>mqttConnected</code> | Logged in to the MQTT server |
| <code>mqttDisconnected</code> | The connection to the MQTT server was lost, WiFi dropping included: once for each loss. Also after each 10 second retry while still not logged in. <strong>Changed in 1.5.0</strong>: before, only after the retries |
| <code>mqttLoginRefused</code> | The MQTT server refused the login: the username or password is wrong, or a device certificate was refused. Only new login details fix it |
| <code>bleConnected</code>, <code>bleDisconnected</code> | A phone connected over BLE, or disconnected. One for each phone |
| <code>tcpConnected</code>, <code>tcpDisconnected</code> | An app connected over TCP, or disconnected. One for each connection |
| <code>clockSet</code> | The clock was set from the <strong>dash</strong> server (<code>enableServerClock()</code>, see <a href="#toc_mqtt_clock">Setting the Clock from the Dash Server</a>) |
| <code>certificateInstalled</code> | A device certificate from the <strong>dash</strong> server was installed (see <a href="#toc_dev_cert">Device Certificates</a>) |
| <code>certificateRefused</code> | The <strong>dash</strong> server wouldn't sign the device's certificate request |
| <code>safEnded</code> | Store and forward's held commands are done (see <a href="#toc_saf">Store and Forward</a>) |
| <code>firmwareUpdated</code> | New firmware is written and the device restarts in about 2 seconds (see <a href="#toc_ota">Firmware Updates from the Dash App</a>) |

<p>A BLE or TCP connection that opens and closes between two calls of <code>run()</code> may not be reported.</p>

<h3 id="toc_s2">Per-Device Keys (S2)</h3>

<p><strong>New in 1.5.0.</strong> BLE and TCP session security (S1) use a key built into every <strong>Dash</strong> app, so any copy of the app can pass the key exchange. With S2, the IoT device makes a key of its own and gives it to the <strong>Dash</strong> server, which passes it only to apps signed in to the device's Dash account (or an account it's shared with). Only those apps can connect over BLE and TCP. Set BLE, TCP or both to <code>DASH_SEC_ENCRYPT_AND_KEY</code>, and connect MQTT to the <strong>Dash</strong> server:</p>

<div><pre><code class="language-none">ble_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY);
...
mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
mqtt_con.enableServerClock(); // So the key can be replaced every few days
wifi.attachConnection(&amp;mqtt_con);
...
tcp_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY);
</code></pre></div>

<p>How it works: at each MQTT login, a new key (or one the server hasn't confirmed yet) goes to the <strong>Dash</strong> server, and the server sends it back once stored. From then on the IoT device is at S2, and tells the app so. Until then it stays at S1, with the built-in key. The serial monitor shows <code>S2: key sent to the Dash server</code> and <code>S2: key confirmed by the Dash server, now at S2</code> (with <code>printMessages</code> on). The key is never printed.</p>

<p>Things to know:</p>

- It needs MQTT to the <strong>Dash</strong> server and a <strong>Dash</strong> app with S2. The app fetches the key from the server. If the app already knows the device from before S2, delete the device in the app and add it again.
- The keys are kept in the ESP32's flash, encrypted under the device's own random key (the same one <a href="#toc_prov_encrypt">Keeping the Passwords Encrypted</a> uses), and survive a restart: the device is at S2 straight away, and no new key is sent.
- A new key is made every 3 days, once the clock has been set (<code>enableServerClock()</code>, or your own). An app that hasn't fetched the new key yet can still use the old one.
- Setting another Dash account from the app (provisioning, over BLE or TCP) forgets the keys at once: back to S1, and a new key goes to the new account at its first login. A new password for the same account keeps them. An MQTT login to another account set some other way (a new default in the sketch) forgets them too.
- To forget the keys yourself (for example on a long button press, if the owner has lost the Dash account), call <code>dashProvision.forgetS2Keys()</code>. The device is back at S1 until the server confirms a new key.
- It adds about 7.5 KB of flash and 200 bytes of RAM to a sketch with BLE and TCP session security, and only to sketches that ask for <code>DASH_SEC_ENCRYPT_AND_KEY</code>.
- ESP32 only, and not on the ESP32-H2 (no WiFi): there BLE stays at S1.

<p>The <strong>DashIO_ESP32_Secure</strong> example uses S2 on both BLE and TCP.</p>

<h3 id="toc_sec_warnings">Security Warnings</h3>

<p><strong>New in 1.5.0.</strong> On the ESP32, a sketch that leaves a security feature off is told so in the serial monitor, with the call that turns it on. Each warning is printed once after the IoT device starts (not again when the WiFi reconnects), whatever the Core Debug Level:</p>

<div><pre><code class="language-none">DashIO: BLE security is off. Call ble_con.setSecurity(DASH_SEC_ENCRYPT_ONLY) before begin() to turn it on (see the guide)
DashIO: TCP security is off. Call tcp_con.setSecurity(DASH_SEC_ENCRYPT_ONLY) before begin() to turn it on (see the guide)
DashIO: the WiFi and Dash passwords are stored unencrypted. Call dashProvision.enableEncryption() before load() to encrypt them (see the guide)
DashIO: the MQTT server's certificate isn't checked. Call mqtt_con.enableCertCheck() to check it (see the guide)
DashIO: the Dash server login uses your password. Call mqtt_con.enableCertificates(dashProvision) to log in with a certificate instead (see the guide)
</code></pre></div>

<p>With BLE or TCP session security at S1, the IoT device recommends S2 instead:</p>

<div><pre><code class="language-none">DashIO: BLE uses the built-in key (S1). Call ble_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY) for a key of its own from the Dash server (S2, see the guide)
</code></pre></div>

<p>The warnings name the objects as the examples do (<code>ble_con</code>, <code>tcp_con</code>, <code>mqtt_con</code>, <code>dashProvision</code>): use your own names. The sections above say what each feature does and costs: <a href="#toc_ble_sec">BLE Session Security</a>, <a href="#toc_tcp_sec">TCP Session Security</a>, <a href="#toc_mqtt_cert">Checking the Server's Certificate</a>, <a href="#toc_dev_cert">Device Certificates</a>, <a href="#toc_s2">Per-Device Keys (S2)</a> and <a href="#toc_prov_encrypt">Keeping the Passwords Encrypted</a>.</p>

<p>If your sketch leaves a feature off on purpose (a test rig, or the serial port wired to other equipment), turn the warnings off in <code>setup()</code>, before anything starts:</p>

<div><pre><code class="language-none">dashDevice.setSecurityWarnings(false);
</code></pre></div>

<p>The warnings are text only: they add a few hundred bytes of flash, and no feature's code. The ESP8266 prints none.</p>

<h3 id="toc_11">Combining BLE, TCP and MQTT</h3>

It's relatively easy to combine the code for two or three connections in one ESP32 IoT device where each connection calls a common processIncomingMessage callback. The latest Espressif Arduino core libraries have significant performance improvements that now allow BLE and WiFi with TCP and MQTT connections to run simultaneously.

BLE and WiFi share one radio. With the ESP32's normal WiFi power save, the router holds messages back while the radio is asleep or busy with BLE, which can delay incoming MQTT and TCP messages by several seconds. For this reason the **DashioESP** library turns WiFi power save off by default. If your IoT device is battery powered and you would rather save power, set <code>wifi.powerSave = true;</code> before <code>wifi.begin()</code>. The setting is applied each time the WiFi connects.

Note that the WiFi MAC address is not identical to the BLE MAC address. Therefore, if you are combining connections, it is best to stick with the WiFi MAC address for your device_ID.

When combining connections, it is useful to create a generic ```sendMessage``` function to reply to an incoming message for a specific connection type. This prevents sending unnecessary reply messages to all connections:

```
void sendMessage(ConnectionType connectionType, const String& message) {
    if (connectionType == TCP_CONN) {
        tcp_con.sendMessage(message);
    } else if (connectionType == BLE_CONN) {
        ble_con.sendMessage(message);
    } else {
        mqtt_con.sendMessage(message);
    }
}
```

<img src="https://dashio.io/wp-content/uploads/2022/09/attention_44_yellow.png" width="20"> <strong>Troubleshooting:</strong> When you have debugged your code, make sure to set your debug level back to **None** to minimise any effects of the debug mechanism on your code performance.

<h3 id="toc_ota">Firmware Updates from the Dash App</h3>

<p><strong>New in 1.5.0.</strong> The <strong>Dash</strong> app can update your device's firmware: it sends the new firmware (the sketch's <code>.bin</code> file) over BLE, TCP or MQTT, or tells the device to fetch a version you've uploaded to the <strong>Dash</strong> server. Two lines turn it on. First, at file scope (outside any function), describe the firmware:</p>

<div><pre><code class="language-none">DASH_FIRMWARE_DESC("MyCompany", "Thermostat1", "1.0.0", "Thermostat");
</code></pre></div>

<p>The four texts are the manufacturer ID (up to 15 characters), the model ID (up to 31), the firmware version (up to 31) and the product name (up to 31). The device only takes new firmware with the same manufacturer and model IDs, and not the version it's already running (an older version is fine, to go back). Change the version for each release.</p>

<p>Then, in <code>setup()</code>, before the connections' <code>begin()</code>:</p>

<div><pre><code class="language-none">dashEnableFirmwareUpdates();
</code></pre></div>

<p>That's all. Build the new version with <strong>Sketch &gt; Export Compiled Binary</strong>, and send the <code>.bin</code> file (not the <code>merged</code> one) from the app. The serial monitor shows the firmware's identity at start-up, each step of an update, and <code>Firmware update: written, restarting in 2 s</code> at the end.</p>

<p>Things to know:</p>

- After an update the device restarts by itself, about 2 seconds after the last piece is written. Just before that, the status callback (<code>dashDevice.setStatusCallback()</code>) gets <code>firmwareUpdated</code>, so your sketch can save what it needs or turn outputs off.
- **New firmware must prove itself.** After the restart, the new firmware has 30 minutes to make one working connection: a message from the app over BLE or TCP, or a login to the <strong>Dash</strong> server over MQTT. Then it's kept (<code>Firmware update: version ... verified over ...</code>). If no connection works in that time, or the device restarts first (a crash, a power cut), it goes back to the previous firmware by itself. So a version that can't connect doesn't leave the device out of reach.
- That check is why both lines go together. <code>DASH_FIRMWARE_DESC</code> stops the ESP32 core from accepting new firmware at start-up, and <code>dashEnableFirmwareUpdates()</code> accepts it once a connection works. A sketch with the first line and not the second would go back after any update (even one from ArduinoOTA) at its next restart. Without <code>DASH_FIRMWARE_DESC</code>, <code>dashEnableFirmwareUpdates()</code> says so in the serial monitor, and updates are refused.
- The partition scheme needs room for two copies of the sketch: the default scheme or <strong>Minimal SPIFFS</strong>, not <strong>Huge APP</strong> (see <a href="#toc_partition">Partition Scheme</a>). With Huge APP an update is refused, and the serial monitor says why.
- An update is checked piece by piece (3000 bytes each), and a damaged or missing piece is asked for again. A 1.3 MB sketch took about 1.5 minutes over TCP on an original ESP32. One update runs at a time: another connection that tries to start one is refused.
- Session security applies as usual: with <code>setSecurity()</code>, only an app that has passed the key exchange can update the device.
- It adds about 15 KB of flash and, while an update runs, about 4 KB of RAM, and only to sketches that call <code>dashEnableFirmwareUpdates()</code>. With MQTT it also gives the MQTT client a bigger receive buffer (about 2.5 KB more RAM), as a piece fetched from the server is about 4 KB.
- A sketch that doesn't call it carries none of that code, only about 300 bytes (550 with session security) for the connections to pass messages on.
- ESP32 only.

This is just the beginning and there is a lot more we can do. Take a look at the examples in the library to see more details.

<h2 id="toc_12">Layout Configuration</h2>

<p><strong>Layout configuration</strong> allows the IoT device to hold a copy of the complete layout of the device as it should appear on the <strong>Dash</strong> app. It includes all infomration for the device, controls (size, colour, style etc.), device views and connections.</p>

<p>When the <strong>Dash</strong> app discovers a new IoT device, it will download the Layout Configuration from the IoT device to display the device controls they way they have been designed by the developer. This is particularly useful developing commercial products and distributing your IoT devices to other users.</p>

<p>To include the Layout Configuration in your IoT device, simply follow these steps:</p>

<ul>
<li><strong>Design your layout</strong> in the <strong>Dash</strong> app and include all controls and connections that you need in your layout.</li>
<li><strong>Export the layout</strong>: Tap on the <strong>Device</strong> button, then tap the <strong>Developer / Export Layout</strong> button.</li>
<li><strong>Select the provisioning setup</strong> that you want (see below for provisioning details) and tap the <strong>Export</strong> button. The Layout Configuration will be emailed to you.</li>
<li><strong>Copy and paste</strong> the C64 configuration text from the email into your Arduino code, assigning it to a pointer to store the text in program memory. Your C64 configuration text will be different to that shown below.</li>
<li><strong>Add the pointer</strong> to the C64 configuration text (configC64Str) as a second attribute to the DashDevice object.</li>
<li><strong>The Layout Config Revision</strong> integer (CONFIG_REV), the third attribute of the DashDevice object, is optional. The device tells the <strong>Dash</strong> app a short code made from the layout, so the app sees a changed layout by itself and you no longer need to raise CONFIG_REV when you change the layout. Sketches that pass it still work.</li>
</ul>

```
const char configC64Str[] PROGMEM =
"lVNNb9swDP0rhQ47CUPiLM2WW2S7bhEndh3V3TAMgxursRZH8mQ5Hy3y30f5I83W7lD4QpOPpPge+Yx84qPx9x8YTecBAesZVRVP"
"0RhNh2RbrarLW5HE9zNvE4ZeFa8QRqU+5AwA8yCaTXxwLKXQSuY3jskivb7BMJEGIj8EImI5S0rAa1UxjDbJHo37vR5GRaKY0HWS"
"E9dJiqVxkleAHUFcc123mQr5AMGM8VWmo0Rzica9j9ZliwhlycEnAEmD0LTO5G7Gxcw0anoeOswpe/gJviFGa6hty1wq8wjGiouQ"
"izXUSHmSX8k8l7uybt8WMu4O/o2ZMGB3PNXZWWWM9q/6WdbIGg1geg7v7B2B7YXvRA3v1P1KG8u5aV2zSdga7vyusfzAa4xJ7DTG"
"wrdpi7f91nDi+L7WsNOIBJHjRgsjklY5cHIFWi34E8QGwPFK8RQGqjaiRGPLMuSBKo2nG1pUmxOk/7fYrW6mNJEqZaoj5z7jmnWR"
"9UqkXYAYeRv/f7FUJaKst2N5ALZMyy45WRp1us1wQI6LDxftgph8aiJE7t9o14VeVTccRCA0MDI4g74Q1f+MEYex58nGdL0r0LEW"
"a+Kfn8uXXqx+E3JNPe/GyTLuFtNf+9uzcyGTCP4KxZa8rPd18A+ZNZfvvw/Dwnvuo95tnp/49xRjAr11Jf2h+eAlkgv9Iu5p82Ez"
"Hpg6a2C7c+pGb97ge66kElyDHAidH4x9HbVnQr0ovG5MQum8s7z2ZuwruJRnlLItX7IF01UBpQRoh3f8kWO9LH4WUmmcJmWGZ7eU"
"YuK7mNphM5FT58Wc7dp9f1xFbAvm8fgH";

DashDevice    dashDevice(DEVICE_TYPE, configC64Str, CONFIG_REV);
```

Here is our Knob and Dial example, with BLE, TCP and MQTT connections and Layout Configuration added:

```
#include "DashioESP.h"

const char configC64Str[] PROGMEM =
"lVNNb9swDP0rhQ47CUPiLM2WW2S7bhEndh3V3TAMgxursRZH8mQ5Hy3y30f5I83W7lD4QpOPpPge+Yx84qPx9x8YTecBAesZVRVP"
"0RhNh2RbrarLW5HE9zNvE4ZeFa8QRqU+5AwA8yCaTXxwLKXQSuY3jskivb7BMJEGIj8EImI5S0rAa1UxjDbJHo37vR5GRaKY0HWS"
"E9dJiqVxkleAHUFcc123mQr5AMGM8VWmo0Rzica9j9ZliwhlycEnAEmD0LTO5G7Gxcw0anoeOswpe/gJviFGa6hty1wq8wjGiouQ"
"izXUSHmSX8k8l7uybt8WMu4O/o2ZMGB3PNXZWWWM9q/6WdbIGg1geg7v7B2B7YXvRA3v1P1KG8u5aV2zSdga7vyusfzAa4xJ7DTG"
"wrdpi7f91nDi+L7WsNOIBJHjRgsjklY5cHIFWi34E8QGwPFK8RQGqjaiRGPLMuSBKo2nG1pUmxOk/7fYrW6mNJEqZaoj5z7jmnWR"
"9UqkXYAYeRv/f7FUJaKst2N5ALZMyy45WRp1us1wQI6LDxftgph8aiJE7t9o14VeVTccRCA0MDI4g74Q1f+MEYex58nGdL0r0LEW"
"a+Kfn8uXXqx+E3JNPe/GyTLuFtNf+9uzcyGTCP4KxZa8rPd18A+ZNZfvvw/Dwnvuo95tnp/49xRjAr11Jf2h+eAlkgv9Iu5p82Ez"
"Hpg6a2C7c+pGb97ge66kElyDHAidH4x9HbVnQr0ovG5MQum8s7z2ZuwruJRnlLItX7IF01UBpQRoh3f8kWO9LH4WUmmcJmWGZ7eU"
"YuK7mNphM5FT58Wc7dp9f1xFbAvm8fgH";

char WIFI_SSID[] = "yourWiFiSSID";
char WIFI_PASSWORD[] = "yourWiFiPassword";

char MQTT_USER[] = "yourMQTTuserName";
char MQTT_PASSWORD[] = "yourMQTTpassword";

DashDevice dashDevice("ESP32_Type", configC64Str, 1);
DashBLE    ble_con(&dashDevice, true);
DashTCP    tcp_con(&dashDevice, true);
DashMQTT   mqtt_con(&dashDevice, true, true);
DashWiFi   wifi;

int dialValue = 0;

void sendMessage(ConnectionType connectionType, const String& message) {
    if (connectionType == TCP_CONN) {
        tcp_con.sendMessage(message);
    } else if (connectionType == BLE_CONN) {
        ble_con.sendMessage(message);
    } else {
        mqtt_con.sendMessage(message);
    }
}

void processStatus(ConnectionType connectionType) {
    String message((char *)0);
    message.reserve(1024);

    message = dashDevice.getKnobMessage("KB01", dialValue);
    message += dashDevice.getDialMessage("D01", dialValue);

    sendMessage(connectionType, message);
}

void processIncomingMessage(MessageData *messageData) {
    switch (messageData->control) {
    case status:
        processStatus(messageData->connectionType);
        break;
    case knob:
        if (messageData->idStr == "KB01") {
            dialValue = messageData->payloadStr.toFloat();
            String message = dashDevice.getDialMessage("D01", dialValue);
            sendMessage(messageData->connectionType, message);
        }
        break;
    }
}

void setup() {
    Serial.begin(115200);
    delay(1000);
    
    dashDevice.setup(wifi.macAddress(), "Joe Name"); // unique deviceID, and device name

    tcp_con.setCallback(&processIncomingMessage);
    wifi.attachConnection(&tcp_con);
    
    mqtt_con.setup(MQTT_USER, MQTT_PASSWORD);
    mqtt_con.setCallback(&processIncomingMessage);
    wifi.attachConnection(&mqtt_con);

    wifi.begin(WIFI_SSID, WIFI_PASSWORD);

    ble_con.setCallback(&processIncomingMessage);
    ble_con.begin();
}

void loop() {
    wifi.run();
    ble_con.run();
}
```

<h2 id="toc_13">Provisioning (Commissioning)</h2>

Provisioning is the method by which the **Dash** app can send user credentials and other setup information to the IoT device and the IoT device will store this data in non-volatile memory.

Details of the provisioning functionality available in an IoT device are contained in the Layout Configuration and must be setup when exporting the Layout Configuration from the <strong>Dash</strong> app.

A provisioning library is available within the Dash library for the ESP32 (DashioProvisionESP.h and DashioProvisionESP.cpp) which stores the following provisioning data to non-volatile memory:

- Device Name
- WiFi SSID
- WiFi Password
- Dash MQTT broker User Name
- Dash MQTT broker Password
- TCP port

The library exposes the following structure to contain the provisioning data:

```
struct DeviceData {
    char deviceName[32 + 1];
    char wifiSSID[32 + 1];
    char wifiPassword[64 + 1];
    char dashUserName[32 + 1];
    char dashPassword[32 + 1];
    uint16_t tcpPort = DEFAULT_TCP_PORT;
    char saved;
};
```

Use the provisioning library as follows:

**Include the library**

```
#include "DashioProvisionESP.h";
```

**Create a provisioning object**

```
DashProvision dashProvision(&dashDevice);
```

**Setup provisioning** in the ```setup()``` function. For the TCP connection, we assign the provisioning information to the WiFi object  or, for an MQTT connection, we assign the provisioning information to the WiFi object and MQTT connection object:

```
// setup
DeviceData defaultDeviceData = {DEVICE_NAME, WIFI_SSID, WIFI_PASSWORD, MQTT_USER, MQTT_PASSWORD};
dashProvision.load(&defaultDeviceData, &onProvisionCallback);

dashDevice.setup(wifi.macAddress());
    
mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
mqtt_con.setCallback(&processIncomingMessage);
    
wifi.attachConnection(&mqtt_con);
wifi.begin(dashProvision.wifiSSID, dashProvision.wifiPassword);
```

Here we update the provisioning object with the default provisioning data (using the <code>DeviceData</code> structure), then load the provisioning data. If the provisioning data has never been saved, then the the default provisionig data will be used. We also include a provision callback (discussed later).

**Add provisioning process message** in the ```processIncomingMessage``` callback from the example above becomes:

```
void processIncomingMessage(MessageData * messageData) {
    switch (messageData->control) {
    case status:
        processStatus(messageData->connectionType);
        break;
    case knob:
        if (messageData->idStr == "KB01") {
            dialValue = messageData->payloadStr.toFloat();
            String message = dashDevice.getDialMessage("D01", dialValue);
            sendMessage(messageData->connectionType, message);
        }
        break;
    default:
        dashProvision.processMessage(messageData);
        break;
    }
}
```

Your IoT device will let the <strong>Dash</strong> app know what provisioning services are available when it down loads the <strong>layout configuration</strong>.

And finally, here is the <code>onProvisionCallback</code>:

```
void onProvisionCallback(ConnectionType connectionType, const String& message, bool commsChanged) {
    sendMessage(connectionType, message);

    if (commsChanged) {
        mqtt_con.setup(dashProvision.dashUserName, dashProvision.dashPassword);
        wifi.begin(dashProvision.wifiSSID, dashProvision.wifiPassword);
    } else { // Must be a name change
        mqtt_con.sendWhoAnnounce(); // Update to announce topic with new name
    }
}
```

<p>The callback has two purposes. Firstly, we send a message back to the <strong>Dash</strong> app to let it know that provisioning is complete. And secondly, if the WiFi or MQTT connection credentials have changed, we need to restart the WiFi or MQTT connection. In the above example we call <code>mqtt_con.setup</code> to update the MQTT connection with the new username and password and <code>wifi.begin</code> to update wifi with the new SSID and password. Alternatively, you could reboot the processor for a fresh start which would also update the MQTT connection and WiFi credentials.</p>

To provision your device, run the <strong>Dash</strong> app and tap the <img src="https://dashio.io/wp-content/uploads/2026/07/iot_many_blue_44.png" width="20"> <strong>All Devices</strong> button and select your device. Tap the <img src="https://dashio.io/wp-content/uploads/2022/09/key_44_blue.png" width="20"> <strong>Provisioning</strong> button and follow the instructions.

<h3 id="toc_prov_name">The Device Name</h3>

<p>The name set from the <strong>Dash</strong> app is kept with the other provisioning data. Two things bring back the sketch's own name, the <code>deviceName</code> in the <code>DeviceData</code> passed to <code>dashProvision.load()</code>:</p>

- The app sends <code>?</code> as the name.
- Firmware with a different device type (the type given to <code>DashDevice</code>) starts on the device. A name chosen for the old product is forgotten, so the new firmware shows its own. The WiFi and Dash logins are kept. A device updated from a release before 1.5.0 has no type stored, so it keeps its name.

<h3 id="toc_prov_reset">Reset and Factory Reset</h3>

<p>The <strong>Dash</strong> app's provisioning menu also has a "Reset Device" button, and a factory reset. <strong>New in 1.5.0:</strong> the provisioning library can handle both. Call <code>enableReset()</code> in <code>setup()</code>, and <code>dashProvision.processMessage()</code> handles them when your callback passes them on (as the <code>default:</code> above does):</p>

<div><pre><code class="language-none">dashProvision.load(&amp;defaultDeviceData, &amp;onProvisionCallback);
dashProvision.enableReset();
</code></pre></div>

- <strong>Reset</strong> (<code>RST</code>): the device replies through your <code>onProvisionCallback</code>, then restarts 2 seconds later.
- <strong>Factory reset</strong> (<code>RST FRST</code>): the device replies, then 2 seconds later erases everything it has stored and restarts. On the ESP32 that's the whole NVS partition: the device name, the WiFi and Dash logins (it starts again with the <code>DeviceData</code> defaults), the passwords' key, S2's keys, BLE bonds, the BLE Button Enable setting, and your sketch's own <code>Preferences</code>. The firmware stays. On the ESP8266: the provisioning and the WiFi settings.

<p>The restart waits on a timer, not a <code>delay()</code>, so the reply goes out first on every connection, MQTT included. The serial monitor shows <code>Restarting in 2 s</code> or <code>Factory reset in 2 s</code>. Your <code>onProvisionCallback</code> gets the reply with <code>commsChanged</code> false, as for a name change.</p>

<p>To factory reset from your own code, for example on a long press of a button, call <code>dashFactoryReset()</code>. It erases the same things and restarts straight away.</p>

<p>It adds about 700 bytes of flash, and only to sketches that call <code>enableReset()</code>. Without it, <code>processMessage()</code> leaves the reset alone, as before 1.5.0, and the sketch can handle it itself. A <code>case resetDevice:</code> in its callback comes before the <code>default:</code>, so <code>dashProvision</code> never sees the message (even with <code>enableReset()</code>). A factory reset then arrives as <code>resetDevice</code> with <code>idStr</code> <code>"FRST"</code>:</p>

<div><pre><code class="language-none">case resetDevice:
    sendMessage(messageData-&gt;connectionType, dashDevice.getResetDeviceMessage());
    delay(2000); // Make sure the above message is sent before resetting
    ESP.restart();
    break;
</code></pre></div>

<h3 id="toc_prov_menu">The Provisioning Menu</h3>

<p><strong>New in 1.5.0.</strong> Beyond the name, logins and reset, the <strong>Dash</strong> app's provisioning menu can hold settings of your own: Menus whose parent is <code>PROV</code> in the layout, with your settings controls inside them (in the <strong>Dash</strong> app's layout editor or python-dashio, a Menu with parent ID <code>PROV</code>). It can also hold the library's own setting, BLE Button Enable (see <a href="#toc_ble_button">BLE Button Enable</a>).</p>

<p>When the app opens the provisioning menu it sends <code>PROV</code>, which reaches your incoming message callback as <code>provisionDevice</code>. Reply with your settings controls' values, then pass the message to <code>dashProvision</code> for the library's setting. A change to one of your settings arrives as for any control:</p>

<div><pre><code class="language-none">case provisionDevice: // The provisioning menu: your settings, then the library's
    if (messageData-&gt;idStr == "") { // The menu opened (otherwise the library's setting changed)
        sendMessage(messageData-&gt;connectionType, dashDevice.getSliderMessage("MAXLVL", maxLevel));
    }
    dashProvision.processMessage(messageData);
    break;
case slider:
    if (messageData-&gt;idStr == "MAXLVL") { // One of your settings, changed in the provisioning menu
        maxLevel = messageData-&gt;payloadStr.toFloat();
        sendMessage(messageData-&gt;connectionType, dashDevice.getSliderMessage("MAXLVL", maxLevel));
    }
    break;
</code></pre></div>

<p>Things to know:</p>

- Call <code>dashProvision.enableProvisioningMenu()</code> in <code>setup()</code>: without it, <code>PROV</code> is ignored, as before 1.5.0. <code>ble_con.enableButton()</code> turns it on for you, and so do the library's other features that read messages of their own (session security, firmware updates, the layout upload).
- The app shows the provisioning menu only when the layout's provisioning setup offers one of the device's own settings, such as the name.
- Keep your settings in your own <code>Preferences</code> namespace, so they survive a restart. A factory reset erases them too.

<h3 id="toc_prov_encrypt">Keeping the Passwords Encrypted</h3>

<p><strong>New in 1.5.0.</strong> The provisioning library keeps the WiFi and Dash passwords in the ESP32's flash. Unless you ask, they're kept as plain text, so anyone who can read the flash (for example with <code>esptool</code> over USB) can read them. Call <code>enableEncryption()</code> in <code>setup()</code>, before <code>load()</code>, and they're kept encrypted:</p>

<div><pre><code class="language-none">DeviceData defaultDeviceData = {DEVICE_NAME, WIFI_SSID, WIFI_PASSWORD, MQTT_USER, MQTT_PASSWORD};
dashProvision.enableEncryption();
dashProvision.load(&amp;defaultDeviceData, &amp;onProvisionCallback);
</code></pre></div>

<p>Things to know:</p>

- The passwords are encrypted with AES-256-GCM under a random key that the library makes for each device the first time, and keeps apart from them. The device name, WiFi SSID and Dash username are kept as before.
- Passwords that a sketch has already stored are encrypted the first time the sketch with <code>enableEncryption()</code> starts, and the plain copies removed. The serial monitor shows <code>Passwords now stored encrypted</code>.
- The ESP32's WiFi driver normally keeps a plain copy of the WiFi password of its own. <code>enableEncryption()</code> turns that off (<code>WiFi.persistent(false)</code>: the library gives the driver the password at each connect, so it doesn't need one), and erases a copy stored before. The serial monitor shows <code>The WiFi driver's stored copy of the WiFi password erased</code>. Call <code>enableEncryption()</code> before anything starts the WiFi.
- A removed plain copy (the library's or the WiFi driver's) is only marked erased: its bytes can stay in the flash until the ESP32 reuses that space. To be sure none is left on a device that has had plain passwords, erase the whole flash once (Tools &gt; Erase All Flash Before Sketch Upload), upload the sketch with <code>enableEncryption()</code>, and provision it again.
- Once the passwords are encrypted, a sketch built without <code>enableEncryption()</code> can't read them: it starts with no passwords, so the device can't join the WiFi or log in. Set them again from the <strong>Dash</strong> app (see above), or put <code>enableEncryption()</code> back. Nothing is lost by putting it back, unless the passwords were set again in the meantime.
- If the stored passwords can't be decrypted (for example, the device's flash was partly erased), the serial monitor shows <code>A stored password couldn't be decrypted: provision the device again</code>, and the device starts with no passwords.
- This stops casual reads of the flash and a copied settings area. It doesn't stop someone with the device in hand who reads the whole flash, key included: for that, turn on the ESP32's flash encryption.
- It adds about 6 KB of flash and 600 bytes of RAM, and only to sketches that call <code>enableEncryption()</code>.
- Without <code>enableEncryption()</code>, <code>load()</code> prints a warning in the serial monitor: see <a href="#toc_sec_warnings">Security Warnings</a>.
- ESP32 only. The ESP8266 keeps the passwords as before.

<p>The <strong>DashIO_ESP32_Secure</strong> example turns this on, with the other security features.</p>

<h1 id="toc_14">Jump In and Build Your Own IoT Device</h1>

When you are ready to create your own IoT device, the Dash Arduino C++ Library will provide you with more details about what you need to know:

<a href="https://dashio.io/arduino-library/">https://dashio.io/arduino-library/</a>
