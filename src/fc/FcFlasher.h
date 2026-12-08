#pragma once
#include <Arduino.h>
#include <WebServer.h>
#include <memory>
#include <vector>
#include "UsbFc.h"
#include "IntelHex.h"
#include "BlockAssembler.h"
#include "DfuLayout.h"

// Flashes Betaflight onto the FC over USB DFU from a .hex uploaded to the web UI (ESP32-S3 only).
// Job: back up "diff all" over the VCP, "bl" into the ROM bootloader, stream the hex into flash
// (erasing each sector on first touch), read every block back, leave DFU, then restore the backup.
class FcFlasher {
public:
    void attach(WebServer& server);

private:
    enum class Job { Idle, Writing, Done, Failed };
    WebServer* web = nullptr;
    UsbFc usb;
    Job job = Job::Idle;
    String message = "Idle";
    String backup;
    std::vector<DfuSector> sectors;
    std::vector<bool> erased;
    struct Written { uint32_t addr; uint32_t crc; };
    std::vector<Written> written;
    std::unique_ptr<IntelHexReader> hex;
    std::unique_ptr<BlockAssembler> blocks;
    size_t blockSize = 0;
    String writeError;

    void reply(bool ok, const String& msg);
    bool fail(const String& msg);
    bool start(bool wantBackup);
    bool data(const String& chunk);
    bool finish();

    // CLI over the VCP
    bool cliRead(String& out, uint32_t timeoutMs);
    bool cliCommand(const String& line, String* out, uint32_t timeoutMs);
    bool cliBackup();
    String cliRestore();

    // DfuSe
    bool getStatus(uint8_t& state, uint8_t& status);
    bool waitState(uint8_t state, uint32_t timeoutMs);
    bool toIdle();
    bool dfuseCommand(uint8_t cmd, uint32_t addr, uint32_t timeoutMs);
    bool writeBlock(uint32_t addr, const uint8_t* data, size_t len);
    bool readBlock(uint32_t addr, uint8_t* data, size_t len);
    bool leaveDfu();

    static const char PAGE[] PROGMEM;
};
