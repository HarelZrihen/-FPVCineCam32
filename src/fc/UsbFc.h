#pragma once
#include <Arduino.h>
#include <usb/usb_host.h>

// Minimal USB host for one flight controller on the ESP32-S3 OTG port (GPIO19 D-, GPIO20 D+).
// It talks to either Betaflight's USB VCP (CDC-ACM) or the STM32 ROM DFU bootloader.
// begin() moves the S3's USB PHY from the serial console to host mode until the next reboot.
class UsbFc {
public:
    enum class Kind { None, Vcp, Dfu, Other };

    bool begin();
    bool started() const { return client != nullptr; }
    Kind kind();                                   // opens a newly attached device when needed
    bool waitFor(Kind wanted, uint32_t timeoutMs); // waits for that kind of device to be open
    static const char* kindName(Kind k);

    // VCP (Betaflight CLI/MSP over USB)
    bool vcpWrite(const char* data, size_t len);
    int vcpRead(uint8_t* buf, size_t max, uint32_t timeoutMs); // bytes read, 0 on timeout, -1 on error

    // DFU (class requests on the DFU interface)
    const String& dfuLayout() const { return layout; }   // DfuSe string of alt setting 0
    uint16_t dfuTransferSize() const { return transferSize; }
    bool dfuRequest(bool in, uint8_t request, uint16_t value, uint8_t* data, uint16_t len, int* got = nullptr);
    static constexpr size_t MAX_CONTROL_DATA = 2048;

private:
    usb_host_client_handle_t client = nullptr;
    usb_device_handle_t dev = nullptr;
    volatile bool devGone = false;
    Kind current = Kind::None;
    uint8_t claimed[2]; uint8_t claimedCount = 0;
    uint8_t commIf = 0, dfuIf = 0, epIn = 0, epOut = 0;
    uint16_t epInMps = 64, transferSize = 0;
    String layout;
    usb_transfer_t* ctrl = nullptr;
    usb_transfer_t* bulkIn = nullptr;
    usb_transfer_t* bulkOut = nullptr;
    SemaphoreHandle_t done = nullptr;
    // Transfer the host library still owns; nothing is reused or submitted until its callback fires.
    usb_transfer_t* volatile inFlight = nullptr;

    void close();
    bool open(uint8_t addr);
    bool inspect();
    bool run(usb_transfer_t* t, uint32_t timeoutMs, bool control);
    bool control(uint8_t reqType, uint8_t request, uint16_t value, uint16_t index, uint8_t* data, uint16_t len, int* got = nullptr);
    String readString(uint8_t index);
    static void libTask(void*);
    static void clientTask(void* arg);
    static void onClientEvent(const usb_host_client_event_msg_t* msg, void* arg);
    static void onTransfer(usb_transfer_t* t);
};
