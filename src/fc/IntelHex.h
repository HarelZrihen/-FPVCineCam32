#pragma once
#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>

// Streaming Intel HEX reader. Input may be split at any byte.
class IntelHexReader {
public:
    // Called once per data record with its absolute address. Return false to abort.
    using Sink = std::function<bool(uint32_t addr, const uint8_t* data, size_t len)>;
    explicit IntelHexReader(Sink sink);
    void reset();                              // clear state, keep sink
    bool feed(const char* text, size_t len);   // false on error (sticky)
    bool end();                                // call after the last feed: handles a final line without newline
    bool finished() const { return eof_; }     // EOF record (type 01) seen
    const char* error() const { return err_; } // "" when no error
    uint32_t lineNumber() const { return line_; }
private:
    bool fail(const char* e) { err_ = e; return false; }
    bool processLine();
    Sink sink_;
    std::string buf_;
    uint32_t base_ = 0, line_ = 1;
    bool eof_ = false;
    const char* err_ = "";
};
