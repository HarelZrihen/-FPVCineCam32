#include "IntelHex.h"

namespace {
const size_t kMaxLine = 1 + 2 * (5 + 255);  // ':' + hex of count,addr,type,data,checksum

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool isWs(char c) { return c == ' ' || c == '\t'; }
}  // namespace

IntelHexReader::IntelHexReader(Sink sink) : sink_(std::move(sink)) { buf_.reserve(kMaxLine + 1); }

void IntelHexReader::reset() {
    buf_.clear();
    base_ = 0; line_ = 1; eof_ = false; err_ = "";
}

bool IntelHexReader::feed(const char* text, size_t len) {
    if (*err_) return false;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (c == '\n' || c == '\r') {
            // '\r' also ends a line, so "\r\n" just yields one empty line; count only '\n'.
            if (!processLine()) return false;
            buf_.clear();
            if (c == '\n') line_++;
        } else {
            if (buf_.size() >= kMaxLine + 8) return fail("line too long");  // slack for padding whitespace
            buf_.push_back(c);
        }
    }
    return true;
}

bool IntelHexReader::end() {
    if (*err_) return false;
    bool ok = processLine();
    buf_.clear();
    return ok;
}

bool IntelHexReader::processLine() {
    size_t b = 0, e = buf_.size();
    while (b < e && isWs(buf_[b])) b++;
    while (e > b && isWs(buf_[e - 1])) e--;
    if (b == e) return true;
    if (eof_) return fail("data after EOF");
    if (buf_[b] != ':') return fail("missing colon");
    size_t n = e - b - 1;  // hex digits
    if (n > kMaxLine - 1) return fail("line too long");
    if (n < 10 || (n & 1)) return fail("bad length");
    uint8_t raw[260];
    uint8_t sum = 0;
    for (size_t i = 0; i < n / 2; i++) {
        int h = hexVal(buf_[b + 1 + 2 * i]), l = hexVal(buf_[b + 2 + 2 * i]);
        if (h < 0 || l < 0) return fail("bad hex digit");
        raw[i] = (uint8_t)(h << 4 | l);
        sum = (uint8_t)(sum + raw[i]);
    }
    size_t count = raw[0];
    if (n / 2 != count + 5) return fail("bad length");
    if (sum != 0) return fail("bad checksum");
    uint32_t off = (uint32_t)raw[1] << 8 | raw[2];
    const uint8_t* data = raw + 4;
    switch (raw[3]) {
    case 0x00:
        if (count && !sink_(base_ + off, data, count)) return fail("write failed");
        return true;
    case 0x01:
        eof_ = true;
        return true;
    case 0x02: case 0x04:
        if (count != 2) return fail("bad length");
        base_ = ((uint32_t)data[0] << 8 | data[1]) << (raw[3] == 0x02 ? 4 : 16);
        return true;
    case 0x03: case 0x05:
        return true;
    default:
        return fail("unsupported record");
    }
}
