#include "FcFlasher.h"
#include <esp_rom_crc.h>

enum : uint8_t { DFU_DNLOAD = 1, DFU_UPLOAD = 2, DFU_GETSTATUS = 3, DFU_CLRSTATUS = 4, DFU_ABORT = 6 };
enum : uint8_t { ST_IDLE = 2, ST_DNLOAD_SYNC = 3, ST_DNBUSY = 4, ST_DNLOAD_IDLE = 5, ST_MANIFEST = 7, ST_ERROR = 10 };
enum : uint8_t { DFUSE_SET_ADDRESS = 0x21, DFUSE_ERASE = 0x41 };

static String jsonEscape(const String& s) {
    String o;
    for (size_t i = 0; i < s.length(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (c == '\n') o += "\\n";
        else if ((uint8_t)c >= 0x20) o += c;
    }
    return o;
}

void FcFlasher::reply(bool ok, const String& msg) {
    web->send(ok ? 200 : 409, "application/json", String("{\"ok\":") + (ok ? "true" : "false") + ",\"msg\":\"" + jsonEscape(msg) + "\"}");
}

bool FcFlasher::fail(const String& msg) {
    job = Job::Failed;
    message = msg;
    Serial.printf("[%8lu ms] FCFLASH: %s\n", (unsigned long)millis(), msg.c_str());
    return false;
}

void FcFlasher::attach(WebServer& server) {
    web = &server;
    server.on("/fc", HTTP_GET, [this]() { web->send_P(200, "text/html", PAGE); });
    server.on("/api/fc/status", HTTP_GET, [this]() {
        const char* jobName[] = {"idle", "writing", "done", "failed"};
        const char* usbName = usb.started() ? UsbFc::kindName(usb.kind()) : "off";
        web->send(200, "application/json", String("{\"job\":\"") + jobName[(int)job] + "\",\"usb\":\"" + usbName +
                  "\",\"msg\":\"" + jsonEscape(message) + "\",\"backup\":" + String(backup.length()) + "}");
    });
    server.on("/api/fc/start", HTTP_POST, [this]() { const bool ok = start(web->arg("backup") != "0"); reply(ok, message); });
    server.on("/api/fc/data", HTTP_POST, [this]() { const bool ok = data(web->arg("plain")); reply(ok, message); });
    server.on("/api/fc/finish", HTTP_POST, [this]() { const bool ok = finish(); reply(ok, message); });
    server.on("/api/fc/backup", HTTP_GET, [this]() {
        web->sendHeader("Content-Disposition", "attachment; filename=\"fc-backup.txt\"");
        web->send(200, "text/plain", backup);
    });
}

bool FcFlasher::start(bool wantBackup) {
    if (!usb.begin()) return fail("USB host failed to start");
    job = Job::Idle;
    // A backup taken before a failed attempt is kept: the FC is then already in DFU and can't give a new one.
    if (!wantBackup) backup = "";
    usb.waitFor(UsbFc::Kind::Vcp, 1500);
    UsbFc::Kind k = usb.kind();
    if (k == UsbFc::Kind::Vcp) {
        // '#' enters the CLI; if it was already open the line is just a comment. Either way a prompt follows.
        if (!cliCommand("#", nullptr, 3000)) return fail("FC CLI did not answer on USB");
        if (wantBackup) {
            backup = "";
            if (!cliBackup()) return fail("Could not read 'diff all' from the FC CLI");
        }
        usb.vcpWrite("bl\r\n", 4);
        if (!usb.waitFor(UsbFc::Kind::Dfu, 10000)) return fail("FC did not come back in DFU mode after 'bl'");
    } else if (k != UsbFc::Kind::Dfu) {
        return fail(k == UsbFc::Kind::None ? "No FC found on USB" : "USB device is not a Betaflight FC or DFU bootloader");
    }

    sectors.clear();
    if (!parseDfuseLayout(usb.dfuLayout().c_str(), sectors)) return fail("Unknown DFU flash layout: " + usb.dfuLayout());
    erased.assign(sectors.size(), false);
    written.clear();
    if (!toIdle()) return fail("DFU bootloader is not responding");

    // Largest block the host stack and the bootloader both accept, found by reading the first sector.
    blockSize = 0;
    static uint8_t probe[2048];
    for (size_t bs = 2048; bs >= 128 && !blockSize; bs /= 2) {
        if (bs <= usb.dfuTransferSize() && readBlock(sectors[0].start, probe, bs)) blockSize = bs;
        else toIdle();
    }
    if (!blockSize) return fail("Cannot read FC flash over DFU (read protection on?)");

    hex.reset(new IntelHexReader([this](uint32_t a, const uint8_t* d, size_t n) { return blocks->add(a, d, n); }));
    blocks.reset(new BlockAssembler(blockSize, [this](uint32_t a, const uint8_t* d, size_t n) { return writeBlock(a, d, n); }));
    writeError = "";
    job = Job::Writing;
    message = String("FC in DFU mode, ") + String(sectors.size()) + " sectors, block " + String(blockSize) +
              (backup.length() ? ", settings backed up" : ", no settings backup");
    Serial.printf("[%8lu ms] FCFLASH: %s (%s)\n", (unsigned long)millis(), message.c_str(), usb.dfuLayout().c_str());
    return true;
}

bool FcFlasher::data(const String& chunk) {
    if (job != Job::Writing) return fail("Flashing has not started");
    if (!hex->feed(chunk.c_str(), chunk.length())) {
        if (writeError.length()) return fail(writeError);
        return fail(String("Bad hex file at line ") + hex->lineNumber() + ": " + hex->error());
    }
    message = String("Written ") + String(written.size() * blockSize / 1024) + " KB";
    return true;
}

bool FcFlasher::finish() {
    if (job != Job::Writing) return fail("Flashing has not started");
    if (!hex->end() || !hex->finished()) return fail("Hex file is incomplete (no end record)");
    if (!blocks->flush()) return fail(writeError.length() ? writeError : String("Write failed"));
    if (written.empty()) return fail("Hex file has no data");

    static uint8_t buf[2048];
    for (const Written& w : written) {
        if (!readBlock(w.addr, buf, blockSize) || esp_rom_crc32_le(0, buf, blockSize) != w.crc)
            return fail(String("Verify failed at 0x") + String(w.addr, HEX) + ", FC left in DFU mode: flash again");
    }
    const size_t kb = written.size() * blockSize / 1024;
    if (!leaveDfu()) return fail("Flashed and verified, but the FC did not leave DFU: power-cycle it");
    job = Job::Done;
    message = String("Flashed and verified ") + kb + " KB.";
    if (!backup.length()) return true;
    if (!usb.waitFor(UsbFc::Kind::Vcp, 15000)) {
        message += " FC did not come back on USB, settings not restored: download the backup and paste it in the CLI.";
        return true;
    }
    delay(1000);  // let the new firmware finish booting before the CLI
    message += " " + cliRestore();
    return true;
}

// ---------------- CLI over the VCP ----------------

bool FcFlasher::cliRead(String& out, uint32_t timeoutMs) {
    uint8_t buf[512];
    const uint32_t start = millis();
    while (millis() - start < timeoutMs) {
        const int n = usb.vcpRead(buf, sizeof(buf), 200);
        if (n < 0) return false;
        for (int i = 0; i < n; ++i) out += (char)buf[i];
        if (out.length() > 128 * 1024) return false;
        // The prompt only counts when nothing follows it.
        if (n == 0 && out.endsWith("\n# ")) return true;
    }
    return false;
}

bool FcFlasher::cliCommand(const String& line, String* out, uint32_t timeoutMs) {
    String reply;
    const String cmd = line + "\r\n";
    if (!usb.vcpWrite(cmd.c_str(), cmd.length())) return false;
    const bool ok = cliRead(reply, timeoutMs);
    if (out) *out = reply;
    return ok;
}

bool FcFlasher::cliBackup() {
    String out;
    if (!cliCommand("diff all", &out, 20000)) return false;
    const int firstLine = out.indexOf('\n');           // drop the echoed command
    const int prompt = out.lastIndexOf("\n# ");         // and the trailing prompt
    if (firstLine < 0 || prompt <= firstLine) return false;
    backup = out.substring(firstLine + 1, prompt + 1);
    return backup.indexOf("# version") >= 0;
}

String FcFlasher::cliRestore() {
    if (!cliCommand("#", nullptr, 3000)) return "Could not open the FC CLI, settings not restored: download the backup.";
    int errors = 0, sent = 0, pos = 0;
    String firstError;
    while (pos < (int)backup.length()) {
        int end = backup.indexOf('\n', pos);
        if (end < 0) end = backup.length();
        String line = backup.substring(pos, end);
        pos = end + 1;
        line.trim();
        if (!line.length() || line[0] == '#') continue;
        if (line == "save") break;  // sent below: it reboots the FC, so it gets no prompt
        String out;
        if (!cliCommand(line, &out, 3000)) return "FC stopped answering during restore: download the backup and paste it in the CLI.";
        ++sent;
        if (out.indexOf("###ERROR") >= 0) { if (!errors) firstError = line; ++errors; }
    }
    usb.vcpWrite("save\r\n", 6);  // the FC reboots, so no prompt comes back
    String msg = String("Settings restored (") + sent + " lines";
    if (errors) msg += String(", ") + errors + " rejected, first: " + firstError;
    return msg + ").";
}

// ---------------- DfuSe ----------------

bool FcFlasher::getStatus(uint8_t& state, uint8_t& status) {
    uint8_t b[6]; int got = 0;
    if (!usb.dfuRequest(true, DFU_GETSTATUS, 0, b, sizeof(b), &got) || got < 6) return false;
    status = b[0];
    state = b[4];
    const uint32_t poll = b[1] | (b[2] << 8) | (b[3] << 16);
    if (poll) delay(min(poll, (uint32_t)5000));
    return true;
}

bool FcFlasher::waitState(uint8_t want, uint32_t timeoutMs) {
    const uint32_t start = millis();
    uint8_t state = 0, status = 0;
    while (millis() - start < timeoutMs) {
        if (!getStatus(state, status)) return false;
        if (status != 0 || state == ST_ERROR) return false;
        if (state == want) return true;
        if (state != ST_DNBUSY && state != ST_DNLOAD_SYNC) return false;
    }
    return false;
}

bool FcFlasher::toIdle() {
    uint8_t state = 0, status = 0;
    if (!getStatus(state, status)) return false;
    if (state == ST_ERROR) usb.dfuRequest(false, DFU_CLRSTATUS, 0, nullptr, 0);
    else if (state != ST_IDLE) usb.dfuRequest(false, DFU_ABORT, 0, nullptr, 0);
    return getStatus(state, status) && state == ST_IDLE;
}

bool FcFlasher::dfuseCommand(uint8_t cmd, uint32_t addr, uint32_t timeoutMs) {
    uint8_t b[5] = {cmd, (uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)(addr >> 16), (uint8_t)(addr >> 24)};
    return usb.dfuRequest(false, DFU_DNLOAD, 0, b, sizeof(b)) && waitState(ST_DNLOAD_IDLE, timeoutMs);
}

bool FcFlasher::writeBlock(uint32_t addr, const uint8_t* d, size_t len) {
    const int s = findSector(sectors, addr);
    if (s < 0 || findSector(sectors, addr + len - 1) != s) { writeError = String("Hex writes outside FC flash at 0x") + String(addr, HEX); return false; }
    if (!sectors[s].writable || !sectors[s].erasable) { writeError = String("Flash at 0x") + String(addr, HEX) + " is not writable"; return false; }
    if (!erased[s]) {
        message = String("Erasing sector at 0x") + String(sectors[s].start, HEX);
        if (!dfuseCommand(DFUSE_ERASE, sectors[s].start, 20000)) { writeError = message + " failed"; return false; }
        erased[s] = true;
    }
    // Set the address for every block: the host may use smaller blocks than the device's transfer size.
    if (!dfuseCommand(DFUSE_SET_ADDRESS, addr, 2000) ||
        !usb.dfuRequest(false, DFU_DNLOAD, 2, const_cast<uint8_t*>(d), len) ||
        !waitState(ST_DNLOAD_IDLE, 2000)) { writeError = String("Write failed at 0x") + String(addr, HEX); return false; }
    written.push_back({addr, esp_rom_crc32_le(0, d, len)});
    return true;
}

bool FcFlasher::readBlock(uint32_t addr, uint8_t* d, size_t len) {
    int got = 0;
    const bool ok = toIdle() && dfuseCommand(DFUSE_SET_ADDRESS, addr, 2000) && toIdle() &&
                    usb.dfuRequest(true, DFU_UPLOAD, 2, d, len, &got) && got == (int)len;
    toIdle();
    return ok;
}

bool FcFlasher::leaveDfu() {
    // DfuSe leave: point at the vector table, send an empty download, and the bootloader jumps to it.
    if (!toIdle() || !dfuseCommand(DFUSE_SET_ADDRESS, sectors[0].start, 2000)) return false;
    if (!usb.dfuRequest(false, DFU_DNLOAD, 2, nullptr, 0)) return false;
    uint8_t state = 0, status = 0;
    getStatus(state, status);  // the device may reset before answering
    return true;
}

const char FcFlasher::PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Flash FC</title>
<style>body{font-family:system-ui,sans-serif;max-width:560px;margin:20px auto;padding:0 14px;background:#111;color:#eee}
button{font-size:16px;padding:10px 18px}progress{width:100%;height:18px}#log{white-space:pre-wrap;background:#1b1b1b;padding:10px;border-radius:6px;min-height:60px}
a{color:#8cf}.warn{color:#fc6}</style></head><body>
<h2>Flash Betaflight to the FC</h2>
<p class="warn">Props off. The FC must be on the ESP32-S3 USB host port. Do not unplug or power off while flashing.</p>
<p><input type="file" id="file" accept=".hex"></p>
<p><label><input type="checkbox" id="bk" checked> Back up settings first and restore them after flashing</label></p>
<p><button id="go">Flash</button></p>
<progress id="bar" value="0" max="1"></progress>
<div id="log"></div>
<p><a href="/api/fc/backup">Download settings backup</a> &middot; <a href="/">Back</a></p>
<script>
const $=id=>document.getElementById(id),log=m=>{$('log').textContent+=m+'\n'};
async function post(url,body){try{const r=await fetch(url,{method:'POST',headers:{'Content-Type':'text/plain'},body:body||''});return await r.json()}catch(e){return{ok:false,msg:'Lost connection to the ESP: '+e}}}
$('go').onclick=async()=>{
 const f=$('file').files[0];if(!f){log('Pick a Betaflight .hex file first.');return}
 const text=await f.text();if(!text.trimStart().startsWith(':')){log('That is not an Intel HEX file.');return}
 $('go').disabled=true;$('log').textContent='';$('bar').value=0;
 try{
  log('Preparing the FC (backup, bootloader)...');
  let r=await post('/api/fc/start?backup='+($('bk').checked?1:0));log(r.msg);if(!r.ok)return;
  const CH=16384;let pos=0;
  while(pos<text.length){let end=Math.min(text.length,pos+CH);if(end<text.length){const nl=text.lastIndexOf('\n',end);if(nl>pos)end=nl+1}
   r=await post('/api/fc/data',text.slice(pos,end));if(!r.ok){log(r.msg);return}pos=end;$('bar').value=pos/text.length}
  log('Verifying, restarting the FC, restoring settings...');
  r=await post('/api/fc/finish');log(r.msg);
 }finally{$('go').disabled=false}
};
</script></body></html>)HTML";
