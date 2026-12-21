// Code the game copies into RAM (see Engine.hpp, "Code the game copies into RAM").
//
// RAM has no fixed code, so code there is known by its bytes: the footprint
// of an entry point pc is every byte the code reachable from pc is made of
// (following branches, JMP abs and JSR into RAM, and running on after a JSR;
// stopping at RTS, RTI, BRK, JMP (ind), an undocumented opcode or the end of
// RAM). Its hash covers pc, the footprint's runs and their bytes.
//
// converter/banked.py (and builder/Converter.cpp) work out footprints and
// hashes the same way from the bytes in the code record: keep the three in step.

#include "Engine.hpp"
#include "Interpreter.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
// Instruction length for each opcode; 0 = undocumented (the walk stops)
const uint8_t kLength[256] = {
    1,2,0,0,0,2,2,0,1,2,1,0,0,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
    3,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
    1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
    1,2,0,0,0,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
    0,2,0,0,2,2,2,0,1,0,1,0,3,3,3,0, 2,2,0,0,2,2,2,0,1,3,1,0,0,3,0,0,
    2,2,2,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,2,2,2,0,1,3,1,0,3,3,3,0,
    2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0,
    2,2,0,0,2,2,2,0,1,2,1,0,3,3,3,0, 2,2,0,0,0,2,2,0,1,3,0,0,0,3,3,0};

bool isRam(uint32_t address) { return address < 0x2000 || (address >= 0x6000 && address < 0x8000); }

// FNV-1a, 64 bits
struct Fnv
{
    uint64_t h = 14695981039346656037ull;   // 0xcbf29ce484222325
    void byte(uint8_t b) { h ^= b; h *= 1099511628211ull; }
    void word(uint16_t w) { byte((uint8_t)w); byte((uint8_t)(w >> 8)); }
};
} // namespace

bool Engine::ramFootprint(uint16_t pc, std::vector<RamRun>& runs)
{
    runs.clear();
    if (!isRam(pc)) return false;
    std::vector<uint8_t> foot(0x8000, 0), seen(0x8000, 0);
    std::vector<uint16_t> work{pc};
    bool any = false;
    while (!work.empty())
    {
        uint32_t at = work.back();
        work.pop_back();
        while (isRam(at) && !seen[at])
        {
            seen[at] = 1;
            foot[at] = 1;                    // the opcode was read: it's part of what the code is
            uint8_t op = readData((uint16_t)at);
            int n = kLength[op];
            if (n == 0 || !isRam(at + n - 1)) break;
            for (int k = 1; k < n; k++) foot[at + k] = 1;
            if (at == pc) any = true;
            uint16_t operand = (uint16_t)(n > 1 ? readData((uint16_t)(at + 1)) | (n > 2 ? readData((uint16_t)(at + 2)) << 8 : 0) : 0);
            uint32_t next = at + n;
            if ((op & 0x1f) == 0x10)                                        // branches
                work.push_back((uint16_t)(next + (int8_t)(operand & 0xff)));
            else if (op == 0x4c) { next = operand; }                        // JMP abs
            else if (op == 0x20) work.push_back(operand);                   // JSR (and on after it)
            else if (op == 0x6c || op == 0x60 || op == 0x40 || op == 0x00) break;   // JMP (), RTS, RTI, BRK
            at = next;
        }
    }
    if (!any) return false;
    for (uint32_t a = 0; a < 0x8000;)
    {
        if (!foot[a]) { a++; continue; }
        uint32_t b = a;
        while (b < 0x8000 && foot[b]) b++;
        runs.push_back({(uint16_t)a, (uint16_t)(b - a)});
        a = b;
    }
    return true;
}

uint64_t Engine::ramHash(uint16_t pc, const RamRun* runs, size_t count)
{
    Fnv f;
    f.word(pc);
    for (size_t r = 0; r < count; r++)
    {
        f.word(runs[r].start);
        f.word(runs[r].length);
        for (uint32_t k = 0; k < runs[r].length; k++) f.byte(readData((uint16_t)(runs[r].start + k)));
    }
    return f.h;
}

bool Engine::logRamEntry(uint16_t pc)
{
    if (!codeLog) return false;
    std::vector<RamRun> runs;
    if (!ramFootprint(pc, runs)) return false;
    uint64_t hash = ramHash(pc, runs.data(), runs.size());
    if (codeLog->hasRamCode(pc, hash)) return true;
    // R pc hash start:bytes start:bytes ...
    std::string line;
    char head[48];
    std::snprintf(head, sizeof head, "R %04X %016llX", (unsigned)pc, (unsigned long long)hash);
    line = head;
    static const char hex[] = "0123456789ABCDEF";
    for (const RamRun& r : runs)
    {
        char at[8];
        std::snprintf(at, sizeof at, " %04X:", (unsigned)r.start);
        line += at;
        for (uint32_t k = 0; k < r.length; k++)
        {
            uint8_t b = readData((uint16_t)(r.start + k));
            line += hex[b >> 4];
            line += hex[b & 15];
        }
    }
    codeLog->ramCode(pc, hash, line);
    return true;
}

void Engine::ramWatchSetup()
{
    ramWatchFor = ramNative;
    ramChecked.assign(ramNative ? ramNative->count : 0, 0);
    ramStackPage.assign(ramChecked.size(), 0);
    ramWatch.assign(0x2800, 0);
    if (!ramNative) return;
    for (int e = 0; e < ramNative->count; e++)
    {
        const RamEntry& entry = ramNative->entries[e];
        for (uint32_t r = 0; r < entry.runCount; r++)
        {
            const RamRun& run = ramNative->runs[entry.firstRun + r];
            for (uint32_t k = 0; k < run.length; k++)
            {
                uint16_t a = (uint16_t)(run.start + k);
                if (a < 0x2000)
                {
                    ramWatch[a & 0x7ff] = 1;
                    if ((a & 0x7ff) >= 0x100 && (a & 0x7ff) < 0x200) ramStackPage[e] = 1;
                }
                else ramWatch[0x800 + (a & 0x1fff)] = 1;
            }
        }
    }
}

int Engine::findRam(int pc)
{
    if (!ramNative || pc < 0 || !isRam((uint32_t)pc)) return -1;
    if (ramWatchFor != ramNative) ramWatchSetup();
    const RamEntry* begin = ramNative->entries;
    const RamEntry* end = begin + ramNative->count;
    const RamEntry* at = std::lower_bound(begin, end, (uint16_t)pc,
                                          [](const RamEntry& e, uint16_t p) { return e.pc < p; });
    // Checked already, and none of its bytes written since?
    for (const RamEntry* e = at; e != end && e->pc == pc; e++)
        if (ramChecked[e - begin] == ramCodeGen && !ramStackPage[e - begin]) return e->group;
    for (const RamEntry* e = at; e != end && e->pc == pc; e++)
        if (ramHash((uint16_t)pc, ramNative->runs + e->firstRun, e->runCount) == e->hash)
        {
            ramChecked[e - begin] = ramCodeGen;
            return e->group;
        }
    return -1;
}
