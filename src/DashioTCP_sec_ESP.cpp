/*
 DashioTCP_sec_ESP.cpp - TCP session security (S3 on TCP, DashioTCP::setSecurity()), ESP32. New in 1.6.0.
 Only linked into a sketch that calls setSecurity().

 As esp-idf-dashio's and DashioGeneric's DashTCP (dashio-connect/dash#224): WHO is answered whatever the session; the
 handshake (CONNECT, SEC TAG) and ENC are handled here; anything else in plain text is dropped. After the handshake
 every message is encrypted, both ways, each client with its own keys and counters. A decrypted message is handled as
 if it had come in plain text. The handshake's replies go in plain text. The session code is the shared Dashio
 library's sec/, the crypto DashioESP's sec/sec_crypto_mbedtls.cpp.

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

#if defined(ESP32) && !defined(CONFIG_IDF_TARGET_ESP32H2)

#include "sec/dashio_security.hpp"  // in the shared Dashio library
#include "sec/dashio_sec_arduino.h" // in the shared Dashio library
#include "DashioControls.h"         // in the shared Dashio library
#include "dashio_s2_esp.h"

namespace {
constexpr size_t TCP_SEC_MAX_PLAINTEXT = 16384; // The longest message encrypted whole (a layout), as DashioGeneric

// Kept here, linked only with setSecurity(). One DashioTCP in a sketch has security (owner)
DashioTCP *owner = nullptr;
DashSecurityLevel securityLevel = DASH_SEC_NONE;
DashSecSession *sessions = nullptr; // One per client

// begin(): S2 recommended (decision 16) when this connection has S1 only. H2: S1 is all it can have
void secStarted() {
#ifndef CONFIG_IDF_TARGET_ESP32H2
    if (securityLevel == DASH_SEC_ENCRYPT_ONLY) {
        static bool warned = false;
        dashSecurityWarning(warned, "DashIO: TCP uses the built-in key (S1). Call tcp_con.setSecurity(DASH_SEC_ENCRYPT_AND_KEY) for a key of its own from the Dash server (S2, see the guide)");
    }
#endif
}
} // namespace

void DashioTCP::setSecurityLevel(DashSecurityLevel level) {
    if ((owner != nullptr) && (owner != this)) {
        Serial.println(F("DashioTCP: only one TCP connection in a sketch can have security"));
        return;
    }
    securityLevel = level;
    if (level == DASH_SEC_NONE) {
        secOps = nullptr;
        return;
    }
    owner = this;
    if (sessions == nullptr) {
        sessions = new DashSecSession[maxTCPclients];
    }
    static const DashTcpSecOps secOpsOn = {secRun, secSend, secStarted}; // Constant: no start-up code
    MessageData::controlHook = dashLibraryControl; // SEC and ENC parsed (and DATA, for the layout upload)
    secOps = &secOpsOn;
}

// Gone, or not taking data: its keys are wiped
void DashioTCP::secDropClient(int index) {
    tcpClients[index].client.stop();
    sessions[index].reset();
}

// As run() without security, with each slot's session wiped for a new client and when its client goes
void DashioTCP::secRun(DashioTCP *tcp) {
    WiFiClient newClient = tcp->wifiServer.accept();
    if (newClient) {
        bool placed = false;
        for (int i = 0; i < tcp->maxTCPclients; ++i) {
            if (!tcp->tcpClients[i].client) {
                newClient.setTimeout(2000);
                tcp->tcpClients[i].client = newClient;
                tcp->tcpClients[i].data = MessageData(TCP_CONN); // Nothing left over from the last client's stream
                sessions[i].reset();                             // A new client starts with no keys
                placed = true;
                break;
            }
        }
        if (!placed) {
            if (tcp->printMessages) {
                Serial.print(F("TCP connection refused: no free client slot (maxTCPclients "));
                Serial.print(tcp->maxTCPclients);
                Serial.println(F(")"));
            }
            newClient.stop();
        }
    }

    for (int i = 0; i < tcp->maxTCPclients; i++) {
        TCPclient &tcpClient = tcp->tcpClients[i];
        if (!tcpClient.client) {
            continue;
        }
        while (tcpClient.client.connected() && (tcpClient.client.available() > 0)) {
            if (tcpClient.data.processChar(tcpClient.client.read())) {
                tcpClient.data.connectionHandle = i; // So the sketch can reply to this client
                tcp->secHandle(i, &tcpClient.data);
            }
        }
        if (!tcpClient.client.connected()) {
            tcp->secDropClient(i);
        }
    }
}

// As sendMessage() without security: a client that doesn't take the data is dropped, or each later send waits as long
bool DashioTCP::secSendRaw(int index, const char *data, size_t len) {
    WiFiClient &client = tcpClients[index].client;
    if (client.write((const uint8_t *)data, len) < len) {
        secDropClient(index);
        if (printMessages) {
            Serial.println(F("TCP client dropped: write timed out"));
        }
        return false;
    }
    return true;
}

// Authenticated: each message encrypted on its own. Not yet: only WHO, in plain text
void DashioTCP::secSend(DashioTCP *tcp, int index, const String& message) {
    int skipped = 0;
    std::string wire = dashSecTcpOutgoing(sessions[index], std::string(message.c_str(), message.length()),
                                          TCP_SEC_MAX_PLAINTEXT, &skipped);
    if (skipped > 0) {
        Serial.print(F("TCP: message(s) not sent, too long to encrypt: "));
        Serial.println(skipped);
    }
    if (!wire.empty() && tcp->secSendRaw(index, wire.data(), wire.size()) && tcp->printMessages) {
        Serial.println(sessions[index].isAuthenticated() ? F("---- TCP Sent (ENC) ----") : F("---- TCP Sent ----"));
        Serial.println(message);
    }
}

// WHO, or a message decrypted from an ENC (CONNECT, SEC and ENC never come encrypted)
void DashioTCP::secHandleMessage(int index, MessageData *message) {
    if ((dashData != nullptr) && dashData->message(message, this)) {
        return; // A firmware update's (every message also shows the connection works)
    }
    switch (message->control) {
    case who:
        sendMessage(dashioDevice->getWhoMessage(dashReportedLevel(securityLevel)), index);
        break;
    case config:
        if (dashioDevice->configC64Str != nullptr) {
            sendMessage(layoutMessage(dashioDevice, message->idStr), index); // Whole: encrypted as one message
        } else if (processTCPmessageCallback != nullptr) {
            processTCPmessageCallback(message);
        }
        break;
    default:
        if (processTCPmessageCallback != nullptr) {
            dashS2CheckProvisioning(message);
            processTCPmessageCallback(message);
        }
        break;
    }
}

void DashioTCP::secHandle(int index, MessageData *message) {
    DashSecSession &session = sessions[index];
    DashioDevice *device = dashioDevice;
    String control = controlName(device, message->control);
    if (printMessages && (message->control != dashEncrypted)) {
        Serial.println(message->getReceivedMessageForPrint(control));
    }

    switch (dashSecTcpIncoming(std::string(control.c_str()))) {
    case DashSecTcpAction::HANDLE:
        secHandleMessage(index, message);
        break;
    case DashSecTcpAction::CONNECT: { // An authenticated client keeps its keys until the new tag
        std::string nonceB64, pubB64;
        DashSecKeys::KeySet keys;
        DashSecPassword password = dashConnectPassword(securityLevel, keys); // S2's current key, or the S1 key
        int ret = session.responderConnect(std::string(message->idStr.c_str()), std::string(message->payloadStr.c_str()),
                                           password.password, password.len, true, nonceB64, pubB64);
        keys.wipe();
        String reply = (ret == 0) ? device->getConnectMessage(nonceB64.c_str(), pubB64.c_str())
                                  : device->getSecurityMessage(SEC_TAG_ID, SEC_FAIL);
        if (printMessages) {
            Serial.println((ret == 0) ? F("TCP: key exchange started") : F("TCP: key exchange failed"));
        }
        secSendRaw(index, reply.c_str(), reply.length());
        break;
    }
    case DashSecTcpAction::SEC: {
        if (message->idStr != SEC_TAG_ID) {
            break; // SEC KEY is the Dash server's
        }
        bool verified = dashVerifyTag(session, securityLevel, message->payloadStr);
        String reply = device->getSecurityMessage(SEC_TAG_ID, verified ? SEC_SUCCESS : SEC_FAIL);
        secSendRaw(index, reply.c_str(), reply.length()); // Everything after this uses the new keys
        if (printMessages) {
            Serial.println(verified ? F("TCP: authenticated") : F("TCP: tag not verified"));
        }
        break;
    }
    case DashSecTcpAction::DECRYPT: {
        std::string plain;
        int ret = -1;
        if (session.isAuthenticated()) {
            ret = session.decryptMessage(std::string(message->deviceID.c_str()), std::string(message->idStr.c_str()),
                                         std::string(message->payloadStr.c_str()),
                                         std::string(message->payloadStr2.c_str()), TCP_SEC_MAX_PLAINTEXT, plain);
        }
        if (ret != 0) {
            if (printMessages) {
                Serial.print(F("TCP: ENC not decrypted: "));
                Serial.println(ret);
            }
            String reply = device->getSecurityMessage(SEC_ENC_ID, SEC_FAIL);
            secSendRaw(index, reply.c_str(), reply.length());
            break;
        }
        std::string decryptedControl = dashSecMessageControl(plain.data(), plain.size());
        if (!dashSecTcpDecryptedAllowed(decryptedControl)) {
            if (printMessages) {
                Serial.print(F("TCP: dropped inside ENC: "));
                Serial.println(decryptedControl.c_str());
            }
            wipe(plain);
            break;
        }
        MessageData decrypted(TCP_CONN);
        decrypted.connectionHandle = index; // Before parsing: a data chunk is checked against its sender as it comes
        bool received = parseDecrypted(plain, decrypted);
        wipe(plain);
        if (received) {
            if (printMessages) { // By type only: it may hold a password
                Serial.print(F("**** TCP Received (ENC) **** "));
                Serial.println(decryptedControl.c_str());
            }
            secHandleMessage(index, &decrypted);
        }
        wipeFields(decrypted);
        break;
    }
    case DashSecTcpAction::DROP:
        if (printMessages) {
            Serial.print(F("TCP: plain message dropped (TCP security): "));
            Serial.println(control);
        }
        break;
    }
}

#endif
