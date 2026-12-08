#include "BlockAssembler.h"
#include <algorithm>
#include <cstring>

BlockAssembler::BlockAssembler(size_t blockSize, Sink sink)
    : bs_(blockSize), sink_(std::move(sink)), buf_(blockSize, 0xFF) {}

void BlockAssembler::reset() { pending_ = false; }

bool BlockAssembler::flush() {
    if (!pending_) return true;
    pending_ = false;
    return sink_(cur_, buf_.data(), bs_);
}

bool BlockAssembler::add(uint32_t addr, const uint8_t* data, size_t len) {
    while (len) {
        uint32_t base = addr & ~(uint32_t)(bs_ - 1);
        if (pending_ && base != cur_ && !flush()) return false;
        if (!pending_) {
            std::fill(buf_.begin(), buf_.end(), 0xFF);
            cur_ = base;
            pending_ = true;
        }
        size_t off = addr - base, n = std::min(len, bs_ - off);
        std::memcpy(buf_.data() + off, data, n);
        addr += (uint32_t)n; data += n; len -= n;
    }
    return true;
}
