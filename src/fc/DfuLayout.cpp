#include "DfuLayout.h"
#include <cstring>

namespace {
void skipSp(const char*& p) { while (*p == ' ' || *p == '\t') p++; }
bool dec(const char*& p, uint32_t& v) {
    if (*p < '0' || *p > '9') return false;
    v = 0;
    while (*p >= '0' && *p <= '9') v = v * 10 + (uint32_t)(*p++ - '0');
    return true;
}
bool hex(const char*& p, uint32_t& v) {
    bool any = false;
    v = 0;
    for (;; p++, any = true) {
        char c = *p;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return any;
        v = v << 4 | (uint32_t)d;
    }
}
}  // namespace

bool parseDfuseLayout(const char* s, std::vector<DfuSector>& out) {
    out.clear();
    const char* p = std::strchr(s, '/');  // name never contains '/'
    while (p && *p == '/') {
        p++; skipSp(p);
        if (p[0] != '0' || (p[1] != 'x' && p[1] != 'X')) return false;
        p += 2;
        uint32_t addr;
        if (!hex(p, addr)) return false;
        skipSp(p);
        if (*p++ != '/') return false;
        for (;;) {
            skipSp(p);
            uint32_t count, size;
            if (!dec(p, count) || count == 0) return false;
            skipSp(p);
            if (*p++ != '*') return false;
            skipSp(p);
            if (!dec(p, size) || size == 0) return false;
            if (*p == 'K') { size <<= 10; p++; }
            else if (*p == 'M') { size <<= 20; p++; }
            skipSp(p);
            if (*p < 'a' || *p > 'g') return false;
            unsigned f = (unsigned)(*p++ - 'a' + 1);
            while (count--) {
                out.push_back({addr, size, (f & 1) != 0, (f & 2) != 0, (f & 4) != 0});
                addr += size;
            }
            skipSp(p);
            if (*p == ',') { p++; continue; }
            break;
        }
    }
    return !out.empty() && !*p;
}

int findSector(const std::vector<DfuSector>& sectors, uint32_t addr) {
    for (size_t i = 0; i < sectors.size(); i++)
        if (addr >= sectors[i].start && addr - sectors[i].start < sectors[i].size) return (int)i;
    return -1;
}
