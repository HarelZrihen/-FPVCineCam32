#include "MspBridge.h"

void MspBridge::begin() {
    server.begin();
    server.setNoDelay(true);
}

void MspBridge::end() {
    client.stop();
    active = false;
    mspClient.setPassthrough(false);
    Serial.printf("[%8lu ms] BRIDGE: client gone, MSP polling resumed\n", (unsigned long)millis());
}

void MspBridge::loop() {
    if (server.hasClient()) {
        // Newest client wins, like Betaflight's own bridge.
        if (active) client.stop();
        client = server.available();
        client.setNoDelay(true);
        mspClient.setPassthrough(true);
        while (port.available()) port.read();  // drop a reply to our own last poll
        active = true;
        Serial.printf("[%8lu ms] BRIDGE: client %s connected, MSP polling paused\n",
                      (unsigned long)millis(), client.remoteIP().toString().c_str());
    }
    if (!active) return;
    if (!client.connected()) { end(); return; }

    uint8_t buf[256];
    int n;
    while ((n = client.available()) > 0) {
        n = client.read(buf, min((size_t)n, sizeof(buf)));
        if (n > 0) port.write(buf, n);
    }
    while ((n = port.available()) > 0) {
        n = port.read(buf, min((size_t)n, sizeof(buf)));
        if (n > 0) client.write(buf, n);
    }
}
