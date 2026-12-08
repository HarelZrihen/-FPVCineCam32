#pragma once
#include <cstdint>
#include <vector>

struct DfuSector { uint32_t start; uint32_t size; bool readable; bool erasable; bool writable; };

// Parses a DfuSe interface string ("@Name /0x08000000/04*016Kg,01*064Kg/...") into one entry
// per sector, in address order. False on malformed input or empty result.
bool parseDfuseLayout(const char* s, std::vector<DfuSector>& out);
// Index of the sector containing addr, or -1.
int findSector(const std::vector<DfuSector>& sectors, uint32_t addr);
