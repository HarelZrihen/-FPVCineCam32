#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "fc/IntelHex.h"
#include "fc/BlockAssembler.h"
#include "fc/DfuLayout.h"

struct Rec { uint32_t addr; std::vector<uint8_t> d; };

static const char* kHex =
    ":020000040800F2\n"          // base 0x08000000
    ":0400000001020304F2\n"      // 4 bytes @ 0x08000000
    ":0400040005060708DE\r\n"    // 4 bytes @ 0x08000004, CRLF
    "\n   \n"
    ":020000040801F1\n"          // base 0x08010000
    ":010010000AE5\n"            // 1 byte @ 0x08010010
    ":00000001FF\n";

static std::string cs(const std::string& body) {  // build a record line with checksum
    unsigned s = 0;
    char b[8];
    std::string out = ":";
    for (size_t i = 0; i < body.size(); i += 2) {
        unsigned v = (unsigned)std::stoul(body.substr(i, 2), nullptr, 16);
        s += v;
    }
    std::snprintf(b, sizeof b, "%02X", (0x100 - (s & 0xFF)) & 0xFF);
    return out + body + b;
}

static bool feedSplit(const std::string& s, size_t chunk, std::vector<Rec>& recs, IntelHexReader*& keep) {
    keep = new IntelHexReader([&recs](uint32_t a, const uint8_t* d, size_t n) {
        recs.push_back({a, std::vector<uint8_t>(d, d + n)});
        return true;
    });
    for (size_t i = 0; i < s.size(); i += chunk)
        if (!keep->feed(s.data() + i, std::min(chunk, s.size() - i))) return false;
    return keep->end();
}

static void testHex() {
    std::string s = kHex;
    // sanity: our test vectors are valid (checksum helper agrees)
    assert(cs("020000040800") == ":020000040800F2");
    assert(cs("0400040005060708") == ":0400040005060708DE");
    assert(cs("010010000A").size() > 0);
    for (size_t chunk : {1u, 2u, 3u, 5u, 7u, 13u, 1000u}) {
        std::vector<Rec> recs;
        IntelHexReader* r;
        bool ok = feedSplit(s, chunk, recs, r);
        if (!ok) std::printf("chunk %zu: %s line %u\n", chunk, r->error(), r->lineNumber());
        assert(ok && r->finished() && !*r->error());
        assert(recs.size() == 3);
        assert(recs[0].addr == 0x08000000 && recs[0].d == (std::vector<uint8_t>{1, 2, 3, 4}));
        assert(recs[1].addr == 0x08000004 && recs[1].d == (std::vector<uint8_t>{5, 6, 7, 8}));
        assert(recs[2].addr == 0x08010010 && recs[2].d.size() == 1 && recs[2].d[0] == 0x0A);
        delete r;
    }
    {  // no trailing newline on EOF still finishes via end()
        std::vector<Rec> recs; IntelHexReader* r;
        assert(feedSplit(":00000001FF", 4, recs, r) && r->finished());
        delete r;
    }
    {  // segment address record (02): base = value<<4
        std::vector<Rec> recs; IntelHexReader* r;
        std::string t = cs("020000021000") + "\n" + cs("01000000AA") + "\n:00000001FF\n";
        assert(feedSplit(t, 6, recs, r) && recs.size() == 1 && recs[0].addr == 0x10000);
        delete r;
    }
    {  // bad checksum, sticky
        std::vector<Rec> recs; IntelHexReader* r;
        std::string t = ":04000000010203040F\n:00000001FF\n";
        assert(!feedSplit(t, 100, recs, r));
        assert(std::strcmp(r->error(), "bad checksum") == 0 && r->lineNumber() == 1);
        assert(!r->feed(":00000001FF\n", 12) && !r->finished());
        r->reset();
        assert(r->feed(":00000001FF\n", 12) && r->finished() && !*r->error());
        delete r;
    }
    {  // data after EOF; whitespace after EOF is fine
        std::vector<Rec> recs; IntelHexReader* r;
        assert(feedSplit(":00000001FF\n \n\n", 4, recs, r));
        delete r;
        std::vector<Rec> recs2; IntelHexReader* r2;
        assert(!feedSplit(":00000001FF\n" + cs("0100000011") + "\n", 4, recs2, r2));
        assert(std::strcmp(r2->error(), "data after EOF") == 0);
        delete r2;
    }
    {  // misc errors
        std::vector<Rec> recs; IntelHexReader* r;
        assert(!feedSplit(":0400000001\n", 100, recs, r) && std::strcmp(r->error(), "bad length") == 0); delete r;
        assert(!feedSplit(":0Z000001FF\n", 100, recs, r) && std::strcmp(r->error(), "bad hex digit") == 0); delete r;
        assert(!feedSplit(std::string(":") + std::string(700, '0') + "\n", 50, recs, r) && std::strcmp(r->error(), "line too long") == 0); delete r;
        assert(!feedSplit((cs("00000006") + "\n"), 100, recs, r) && std::strcmp(r->error(), "unsupported record") == 0); delete r;
    }
    {  // sink failure; types 03/05 ignored
        IntelHexReader r([](uint32_t, const uint8_t*, size_t) { return false; });
        std::string t = cs("0400000300000000") + "\n" + cs("0400000500000000") + "\n" + cs("0100000011") + "\n";
        assert(!r.feed(t.data(), t.size()) && std::strcmp(r.error(), "write failed") == 0);
        assert(r.lineNumber() == 3);
    }
}

static void testBlocks() {
    std::vector<Rec> out;
    BlockAssembler b(16, [&out](uint32_t a, const uint8_t* d, size_t n) {
        out.push_back({a, std::vector<uint8_t>(d, d + n)});
        return true;
    });
    assert(b.blockSize() == 16);
    const uint8_t x[] = {1, 2, 3, 4}, y[] = {9, 9};
    assert(b.add(0x100, x, 4) && b.add(0x108, y, 2));  // same block, gap 4..7
    assert(out.empty());
    assert(b.add(0x110, y, 1));  // new block -> emits first
    assert(out.size() == 1 && out[0].addr == 0x100 && out[0].d.size() == 16);
    for (int i = 0; i < 16; i++) {
        uint8_t e = i < 4 ? (uint8_t)(i + 1) : (i == 8 || i == 9) ? 9 : 0xFF;
        assert(out[0].d[(size_t)i] == e);
    }
    assert(b.flush() && out.size() == 2 && out[1].addr == 0x110 && out[1].d[0] == 9 && out[1].d[1] == 0xFF);
    assert(b.flush() && out.size() == 2);  // nothing pending
    uint8_t big[20];
    std::memset(big, 0x55, sizeof big);
    assert(b.add(0x20C, big, 20) && b.flush());  // crosses 0x210 and 0x220
    assert(out.size() == 4 && out[2].addr == 0x200 && out[2].d[0xB] == 0xFF && out[2].d[0xC] == 0x55);
    assert(out[3].addr == 0x210 && out[3].d[15] == 0x55);
    out.clear();
    assert(b.add(0x40, x, 4) && b.add(0x00, x, 4) && b.flush());  // backwards -> new block
    assert(out.size() == 2 && out[0].addr == 0x40 && out[1].addr == 0);
    BlockAssembler f(16, [](uint32_t, const uint8_t*, size_t) { return false; });
    assert(f.add(0, x, 4) && !f.flush());
}

static void testLayout() {
    std::vector<DfuSector> s;
    assert(parseDfuseLayout("@Internal Flash  /0x08000000/04*016Kg,01*064Kg,07*128Kg", s));
    assert(s.size() == 12);
    assert(s[0].start == 0x08000000 && s[0].size == 16384);
    assert(s[3].start == 0x0800C000 && s[3].size == 16384);
    assert(s[4].start == 0x08010000 && s[4].size == 65536);
    assert(s[5].start == 0x08020000 && s[5].size == 131072);
    assert(s[11].start == 0x080E0000);
    assert(s[0].readable && s[0].erasable && s[0].writable);  // 'g' = 7
    assert(findSector(s, 0x08000000) == 0 && findSector(s, 0x0800FFFF) == 3);
    assert(findSector(s, 0x08010000) == 4 && findSector(s, 0x080FFFFF) == 11);
    assert(findSector(s, 0x08100000) == -1 && findSector(s, 0x07FFFFFF) == -1);

    assert(parseDfuseLayout("@Internal Flash  /0x08000000/8*128Kg/0x08100000/8*128Kg", s));
    assert(s.size() == 16 && s[7].start == 0x080E0000 && s[8].start == 0x08100000 && s[15].start == 0x081E0000);
    assert(findSector(s, 0x08100000) == 8 && findSector(s, 0x080FFFFF) == 7);

    assert(parseDfuseLayout("@Internal Flash   /0x08000000/16*128Kg", s));
    assert(s.size() == 16 && s[15].start == 0x08000000 + 15 * 0x20000 && s[15].size == 0x20000);
    assert(findSector(s, 0x081FFFFF) == 15 && findSector(s, 0x08200000) == -1);

    assert(parseDfuseLayout("@Flash/0x0/2*1Mb,1*512 a", s));  // M unit, bytes unit, flags
    assert(s.size() == 3 && s[1].size == 1048576 && s[2].size == 512 && s[2].start == 0x200000);
    assert(!s[0].readable && s[0].erasable && !s[0].writable);   // 'b' = 2
    assert(s[2].readable && !s[2].erasable);                      // 'a' = 1

    for (const char* bad : {"", "@NoSlash", "@X /0x08000000/", "@X /08000000/1*1Kg", "@X /0x08000000/0*1Kg",
                            "@X /0x08000000/1*1Kz", "@X /0x08000000/1x1Kg", "@X /0x/1*1Kg", "@X /0x0/1*1Kg,", "@X /0x0/1*1Kg junk"})
        assert(!parseDfuseLayout(bad, s));
}

int main() {
    testHex();
    testBlocks();
    testLayout();
    std::puts("fc_test OK");
}
