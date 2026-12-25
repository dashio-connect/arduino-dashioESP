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
#include "DashioStoreAndForward.h"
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

// Store and forward (enableStoreAndForward(), which includes the layout upload): DashStoreAndForward (Dashio) says
// when to send STE SAF and when safEnded is due. Login is seen in run() as state becoming subscribed: run() calls
// this before it takes a message, so before the session's first message is handled
DashStoreAndForward saf;

bool handleStoreAndForward(DashioMQTT *mqtt, MessageData *message) {
    if (message != nullptr) {
        DashStoreAndForward::report(mqtt->dashioDevice, saf.received(message, upload.busy()));
        return handleLayoutUpload(mqtt, message); // SAF END isn't taken: it still reaches the sketch's callback
    }
    String ste((char *)0);
    DashSafEvent event = saf.tick(mqtt->dashioDevice, mqtt->state == subscribed, upload.busy(), millis(), ste);
    if (ste.length() > 0) {
        mqtt->sendMessage(ste, announce_topic);
    }
    DashStoreAndForward::report(mqtt->dashioDevice, event);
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
