#pragma once
#include <cstdint>
#include <cstddef>
#include <functional>
#include <vector>

// Groups arbitrary (addr, data) writes into aligned fixed-size blocks padded with 0xFF.
class BlockAssembler {
public:
    // addr is aligned to blockSize and len == blockSize, always.
    using Sink = std::function<bool(uint32_t addr, const uint8_t* data, size_t len)>;
    BlockAssembler(size_t blockSize, Sink sink);  // blockSize power of two, <= 4096
    bool add(uint32_t addr, const uint8_t* data, size_t len);
    bool flush();  // emit the pending partial block
    void reset();  // drop pending data
    size_t blockSize() const { return bs_; }
private:
    size_t bs_;
    Sink sink_;
    std::vector<uint8_t> buf_;
    uint32_t cur_ = 0;
    bool pending_ = false;
};
