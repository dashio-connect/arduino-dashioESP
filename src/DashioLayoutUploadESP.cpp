/*
 DashioLayoutUploadESP.cpp - DashioMQTT::enableLayoutUpload(): the layout to the Dash server in acknowledged pieces.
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

#include "DashioESP.h"

#ifdef ESP32
#include "DashioServerUpload.h"
#include "DashioControls.h"

// Only linked into a sketch that calls enableLayoutUpload(): DashioMQTT reaches it through layoutUpload. One upload at a
// time, and only the MQTT connection's loop() side calls it (run() and handleMessage()), so no lock is needed
namespace {
DashServerUpload upload;

bool handleLayoutUpload(DashioMQTT *mqtt, MessageData *message) {
    String reply((char *)0);
    if (message == nullptr) {
        reply = upload.tick(millis());
    } else if ((message->control == config) && (message->idStr == DASH_SERVER_ID)) { // CFG DASH <columns>
        reply = upload.start(mqtt->dashioDevice, message->payloadStr, millis());
    } else if ((message->control == dataTransfer) && (message->idStr == "CFG")) { // DATA CFG SVR_ACK|SVR_NACK
        reply = upload.reply(message, millis()); // Other DATA (e.g. a firmware update's) goes on
    } else {
        return false;
    }
    if (reply.length() > 0) {
        mqtt->sendMessage(reply, announce_topic);
    }
    return true;
}

// Store and forward (enableStoreAndForward(), which includes the layout upload). At each login the device asks the
// server to hold the app's commands while it's away (STE SAF, after WHO: the server remembers it, so it takes effect
// from the next login), and the server sends the held commands after WHO, then SAF END. safEnded tells the sketch
// they've all been to its callback, or that none came in 5 s (the first login, SaF switched off for the device, an
// older server). If the server asked for the layout first, safEnded waits for the upload, so a sketch that
// disconnects on it doesn't cut the upload off. Login is seen in run() as state becoming subscribed: run() calls
// this before it takes a message, so before the session's first message is handled
const uint32_t SAF_END_TIMEOUT_MS = 5000;

struct StoreAndForward {
    MQTTstate lastState = notReady;
    bool waiting = false; // For SAF END
    bool endHeld = false; // SAF END came during the layout upload
    uint32_t loginMs = 0;
};
StoreAndForward saf;

void endStoreAndForward(DashioMQTT *mqtt, bool timedOut) {
    saf.waiting = false;
    saf.endHeld = false;
    Serial.println(timedOut ? F("Store and forward: no SAF END from the Dash server") : F("Store and forward: held messages done"));
    mqtt->dashioDevice->onStatusCallback(safEnded);
}

bool handleStoreAndForward(DashioMQTT *mqtt, MessageData *message) {
    if (message != nullptr) {
        if ((message->control == storeAndForward) && (message->idStr == SAF_END_ID) && saf.waiting && !saf.endHeld) {
            if (upload.busy()) {
                saf.endHeld = true;
            } else {
                endStoreAndForward(mqtt, false);
            }
            return false; // SAF END still reaches the sketch's callback, as before
        }
        return handleLayoutUpload(mqtt, message);
    }

    MQTTstate state = mqtt->state;
    if ((state == subscribed) && (saf.lastState != subscribed)) { // Logged in: WHO has gone
        String ste((char *)0);
        ste += DELIM;
        ste += mqtt->dashioDevice->deviceID;
        ste += F("\tSTE\tSAF\n");
        mqtt->sendMessage(ste, announce_topic);
        saf.waiting = true;
        saf.endHeld = false;
        saf.loginMs = millis();
    } else if (state != subscribed) {
        saf.waiting = false; // The connection dropped: the next login starts again
        saf.endHeld = false;
    }
    saf.lastState = state;
    if (saf.endHeld && !upload.busy()) {
        endStoreAndForward(mqtt, false);
    } else if (saf.waiting && !saf.endHeld && ((millis() - saf.loginMs) > SAF_END_TIMEOUT_MS)) {
        endStoreAndForward(mqtt, true);
    }
    return handleLayoutUpload(mqtt, nullptr);
}
} // namespace

void DashioMQTT::enableStoreAndForward() {
    layoutUpload = &handleStoreAndForward;
    MessageData::controlHook = dashLibraryControl; // DATA parsed for the layout upload (and SEC, ENC, as session security needs)
}

void DashioMQTT::enableLayoutUpload() {
    layoutUpload = &handleLayoutUpload;
    MessageData::controlHook = dashLibraryControl; // DATA parsed (and SEC, ENC, as session security needs)
}
#endif
