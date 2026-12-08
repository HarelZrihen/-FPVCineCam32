#pragma once
#include <WiFi.h>
#include "MspClient.h"

// Passes the FC's MSP UART through to one TCP client, so the Betaflight app can
// connect over the setup Wi-Fi at tcp://192.168.4.1:5761. While a client is
// connected our own MSP polling is paused: MSP replies carry no requester tag.
class MspBridge {
public:
    static constexpr uint16_t PORT = 5761;  // same port as Betaflight's own bridge and SITL

    MspBridge(HardwareSerial& serial, MspClient& msp) : port(serial), mspClient(msp) {}
    void begin();
    void loop();

private:
    HardwareSerial& port;
    MspClient& mspClient;
    WiFiServer server{PORT, 1};
    WiFiClient client;
    bool active = false;

    void end();
};
