// Code the game copies into work RAM (see snes/converter/ramcode65816.py).
//
// RAM has no fixed code, so a piece of code there is known by its bytes: its
// footprint is every byte of the instructions reachable from its entry point
// in its M/X/E state (walk()), and its hash covers the entry, the state and
// those bytes. Interpreted code entering RAM is logged as an "R" line of the
// code record with its footprint; the converter translates it, and the
// program runs the translation only while the footprint holds the same bytes.
// Every byte of every translated footprint is watched (SNESBus::ramWatch):
// writing one makes the translations be checked again before they run, and
// stops translated RAM code that is running at its next instruction.
//
// ramcode65816.py walks and hashes the same way: keep the two in step (the
// opcode tables come from it, snes/tools/ramtable.py).

#include "SnesEngine.hpp"
#include "SnesGen.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "RamTables.inc"

namespace
{
enum { K_NEXT, K_REP, K_SEP, K_BRANCH, K_BRA, K_BRL, K_JMP, K_JSR, K_CALL, K_STOP };
const size_t kMaxInsns = 4096;

bool isRam(uint8_t bank, uint32_t a)
{
    return bank == 0x7E || bank == 0x7F || ((bank & 0x7F) < 0x40 && a < 0x2000);
}
uint32_t ramIndex(uint8_t bank, uint32_t a)
{
    return (bank == 0x7E || bank == 0x7F) ? (((uint32_t)(bank & 1) << 16) | a) : a;
}
int insnLength(uint8_t op, int st)
{
    int n = kRamLen[op] & 0x0F;
    bool m8 = st == 4 || (st & 2), x8 = st == 4 || (st & 1);
    if ((kRamLen[op] & 0x10) && !m8) n++;
    if ((kRamLen[op] & 0x20) && !x8) n++;
    return n;
}
int afterRepSep(int st, bool sep, uint8_t v)
{
    if (st == 4) return 4;
    int m = (st >> 1) & 1, x = st & 1;
    if (v & 0x20) m = sep ? 1 : 0;
    if (v & 0x10) x = sep ? 1 : 0;
    return (m << 1) | x;
}

struct Fnv
{
    uint64_t h = 14695981039346656037ull;
    void byte(uint8_t b) { h ^= b; h *= 1099511628211ull; }
    void u24(uint32_t v) { byte((uint8_t)v); byte((uint8_t)(v >> 8)); byte((uint8_t)(v >> 16)); }
};
}

bool SnesEngine::isRamAddress(uint32_t addr)
{
    return isRam((uint8_t)(addr >> 16), addr & 0xFFFF);
}

// The instructions reachable from entry in state, as keys ((pc << 3) | state,
// in the entry's bank), and their bytes as (index, length) runs of work RAM
bool SnesEngine::ramWalk(uint32_t entry, int state, std::vector<uint32_t>& keys,
                         std::vector<std::pair<uint32_t, uint32_t>>& runs) const
{
    keys.clear();
    runs.clear();
    uint8_t bank = entry >> 16;
    if (!isRam(bank, entry & 0xFFFF)) return false;
    const uint8_t* wram = bus.wram;
    std::vector<uint8_t> foot(0x20000, 0);
    std::vector<std::pair<uint32_t, int>> work{ { entry & 0xFFFF, state } };
    std::vector<uint32_t> seen;   // keys, kept sorted
    auto wasSeen = [&](uint32_t k) { return std::binary_search(seen.begin(), seen.end(), k); };
    while (!work.empty() && keys.size() < kMaxInsns) {
        uint32_t pc = work.back().first;
        int st = work.back().second;
        work.pop_back();
        while (keys.size() < kMaxInsns) {
            uint32_t k = (pc << 3) | (uint32_t)st;
            if (wasSeen(k) || !isRam(bank, pc)) break;
            uint8_t op = wram[ramIndex(bank, pc)];
            int n = insnLength(op, st);
            if (pc + n > 0x10000 || !isRam(bank, pc + n - 1)) break;
            uint8_t o0 = n > 1 ? wram[ramIndex(bank, pc + 1)] : 0, o1 = n > 2 ? wram[ramIndex(bank, pc + 2)] : 0;
            uint8_t o2 = n > 3 ? wram[ramIndex(bank, pc + 3)] : 0;
            seen.insert(std::upper_bound(seen.begin(), seen.end(), k), k);
            keys.push_back(k);
            for (int i = 0; i < n; i++) foot[ramIndex(bank, pc + i)] = 1;
            uint32_t nxt = pc + n;
            int rel = (int8_t)o0;
            int kind = kRamKind[op];
            if ((op == 0x5C || op == 0x22) && o2 == bank) kind = op == 0x5C ? K_JMP : K_JSR;   // (JML / JSL to this bank)
            switch (kind) {
            case K_REP: case K_SEP: st = afterRepSep(st, kind == K_SEP, o0); pc = nxt; break;
            case K_BRANCH: work.push_back({ (nxt + rel) & 0xFFFF, st }); pc = nxt; break;
            case K_BRA: pc = (nxt + rel) & 0xFFFF; break;
            case K_BRL: pc = (nxt + (o0 | (o1 << 8))) & 0xFFFF; break;
            case K_JMP: pc = o0 | (o1 << 8); break;
            case K_JSR: work.push_back({ (uint32_t)(o0 | (o1 << 8)), st }); pc = nxt; break;
            case K_STOP: pc = 0x10000; break;      // (not RAM: the inner loop ends)
            default: pc = nxt; break;
            }
            if (pc >= 0x10000) break;
        }
    }
    if (keys.empty()) return false;
    for (uint32_t i = 0; i < 0x20000;) {
        if (!foot[i]) { i++; continue; }
        uint32_t j = i;
        while (j < 0x20000 && foot[j]) j++;
        runs.push_back({ i, j - i });
        i = j;
    }
    return true;
}

// FNV-1a (64 bits) of the entry (3 bytes, low first), the state, and each
// run's start (3 bytes), length (2 bytes) and bytes
template <class Run, class Start, class Length>
static uint64_t hashRuns(const uint8_t* wram, uint32_t entry, int state, const Run* runs, size_t count,
                         Start start, Length length)
{
    Fnv f;
    f.u24(entry);
    f.byte((uint8_t)state);
    for (size_t r = 0; r < count; r++) {
        uint32_t s = start(runs[r]), n = length(runs[r]);
        f.u24(s);
        f.byte((uint8_t)n);
        f.byte((uint8_t)(n >> 8));
        for (uint32_t k = 0; k < n; k++) f.byte(wram[(s + k) & 0x1FFFF]);
    }
    return f.h;
}

uint64_t SnesEngine::ramHash(uint32_t entry, int state, const std::pair<uint32_t, uint32_t>* runs, size_t count) const
{
    return hashRuns(bus.wram, entry, state, runs, count, [](const std::pair<uint32_t, uint32_t>& r) { return r.first; },
                    [](const std::pair<uint32_t, uint32_t>& r) { return r.second; });
}

// Interpreted code at addr (RAM) in state that nothing logged this frame
// covers: unless code logged before covers it with the bytes RAM holds now,
// its "R" line, R BBAAAA STATE HASH 7EIIII:bytes ... And the code it goes
// on to in RAM that its walk doesn't take in: JML / JSL into another bank,
// and JMP (abs) / JML [abs] through a pointer in RAM (where it points now),
// each logged as an entry of its own (depth: how far down that is)
void SnesEngine::logRamEntry(uint32_t addr, int state, int depth)
{
    uint32_t bankKey = (addr >> 16) << 19, key = bankKey | (addr & 0xFFFF) << 3 | (uint32_t)state;
    auto known = ramLoggedByKey.find(key);
    if (known != ramLoggedByKey.end())
        for (uint32_t i : known->second) {
            const LoggedRam& l = ramLogged[i];
            if (ramHash(l.entry, l.state, l.runs.data(), l.runs.size()) != l.hash) continue;
            for (uint32_t k : l.keys) ramCovered.insert(k);
            return;
        }
    LoggedRam l;
    std::vector<uint32_t> keys;
    if (!ramWalk(addr, state, keys, l.runs)) return;
    for (uint32_t& k : keys) k |= bankKey;
    for (uint32_t k : keys) ramCovered.insert(k);
    // (code that keeps changing: a few versions of each entry point are enough)
    if (++ramVersions[key] > 32) return;
    l.entry = addr;
    l.state = state;
    l.hash = ramHash(addr, state, l.runs.data(), l.runs.size());
    l.keys = keys;
    auto id = std::make_pair((addr << 3) | (uint32_t)state, l.hash);
    if (!ramRecord.count(id)) {
        static const char* const names[5] = { "mx", "mX", "Mx", "MX", "E" };
        static const char hex[] = "0123456789ABCDEF";
        char head[64];
        snprintf(head, sizeof head, "R %06X %s %016llX", addr, names[state], (unsigned long long)l.hash);
        std::string line = head;
        for (const auto& r : l.runs) {
            char at[16];
            snprintf(at, sizeof at, " %06X:", 0x7E0000 + r.first);
            line += at;
            for (uint32_t k = 0; k < r.second; k++) {
                uint8_t b = bus.wram[r.first + k];
                line += hex[b >> 4];
                line += hex[b & 15];
            }
        }
        ramRecord[id] = line;
        codeRecordChanged = true;
    }
    uint32_t index = (uint32_t)ramLogged.size();
    for (uint32_t k : keys) ramLoggedByKey[k].push_back(index);
    ramLogged.push_back(std::move(l));

    if (depth >= 4) return;
    uint8_t bank = (uint8_t)(addr >> 16);
    std::vector<std::pair<uint32_t, int>> next;
    for (uint32_t k : keys) {
        uint32_t pc = (k >> 3) & 0xFFFF;
        int st = (int)(k & 7);
        const uint8_t* w = bus.wram;
        auto at = [&](uint32_t a) { return w[ramIndex(bank, a & 0xFFFF)]; };
        uint8_t op = at(pc);
        uint32_t to = 0;
        bool have = false;
        if ((op == 0x5C || op == 0x22) && at(pc + 3) != bank) {
            to = (uint32_t)at(pc + 3) << 16 | at(pc + 2) << 8 | at(pc + 1);
            have = true;
        } else if (op == 0x6C || op == 0xDC) {
            uint32_t p = (uint32_t)(at(pc + 2) << 8 | at(pc + 1));
            if (p < 0x2000 - 2) {         // (the pointer is in bank 0: in work RAM below $2000)
                to = (uint32_t)(w[p + 1] << 8 | w[p]);
                to |= op == 0x6C ? (uint32_t)bank << 16 : (uint32_t)w[p + 2] << 16;
                have = true;
            }
        }
        if (have && isRam((uint8_t)(to >> 16), to & 0xFFFF)
            && !ramCovered.count(((to >> 16) << 19) | (to & 0xFFFF) << 3 | (uint32_t)st))
            next.push_back({ to, st });
    }
    for (auto& n : next) logRamEntry(n.first, n.second, depth + 1);
}

void SnesEngine::setRamNative(const RamNative* ram)
{
    ramNative = ram;
    ramWatchBytes.assign(0x20000, 0);
    ramChecked.assign(ram ? ram->entryCount : 0, 0);
    bus.ramWatch = nullptr;
    if (!ram || !ram->entryCount) return;
    for (int e = 0; e < ram->entryCount; e++) {
        const RamEntry& en = ram->entries[e];
        for (uint32_t r = 0; r < en.runCount; r++) {
            const RamRun& run = ram->runs[en.firstRun + r];
            for (uint32_t k = 0; k < run.length; k++) ramWatchBytes[(run.start + k) & 0x1FFFF] = 1;
        }
    }
    bus.ramWatch = ramWatchBytes.data();
}

// Runs the translation of the RAM code at PB:PC in the current state, if
// there is one whose bytes are what RAM holds now
bool SnesEngine::runRam()
{
    CPU65816::Regs& r = cpu.r;
    if (!isRam(r.PB, r.PC)) return false;
    uint32_t key = ((uint32_t)r.PB << 19) | s2c::keyOf(r);
    const RamInsn* begin = ramNative->insns;
    const RamInsn* end = begin + ramNative->insnCount;
    const RamInsn* at = std::lower_bound(begin, end, key, [](const RamInsn& i, uint32_t k) { return i.key < k; });
    for (; at != end && at->key == key; at++) {
        uint32_t e = at->entry;
        const RamEntry& en = ramNative->entries[e];
        if (ramChecked[e] != bus.ramGen) {
            uint64_t h = hashRuns(bus.wram, en.entry, en.state, ramNative->runs + en.firstRun, en.runCount,
                                  [](const RamRun& x) { return x.start; }, [](const RamRun& x) { return x.length; });
            if (h != en.hash) continue;
            ramChecked[e] = bus.ramGen;
        }
        bus.ramRunning = true;
        bus.ramLeave = false;
        bool ran = en.fn(*this, s2c::keyOf(r));
        bus.ramRunning = false;
        if (bus.ramLeave) { bus.ramLeave = false; updateStop(); }
        if (ran) { nativeEntries++; return true; }
    }
    return false;
}
