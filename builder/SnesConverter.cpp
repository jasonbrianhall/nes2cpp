// SNES ROM -> C++: a port of snes/converter/snes2cpp.py, emit65816.py,
// opcodes65816.py and ramcode65816.py (see SnesConverter.hpp). The Python
// is the reference: this writes the same files byte for byte, and finds the
// code in the same order (which decides what a PLP after a PHP is decoded
// with), so the comments here are short; the Python's explain.

#include "SnesConverter.hpp"
#include "Sha256.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace nes2cpp
{
namespace
{

std::string fmt(const char* f, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}
std::string h(long v) { return fmt("0x%lx", v); }

// ---------------------------------------------------------------- opcodes65816.py
enum Mode { IMP, ACC, IMM_M, IMM_X, IMM8, DP, DPX, DPY, IND, INDX, INDY, INDL, INDLY, ABS, ABSX, ABSY, LONG,
            LONGX, SR, SRIY, REL, RELL, ABSIND, ABSINDX, ABSINDL, BLK, PEA, PEI, PER, WDM };
const int kOperandBytes[] = { 0, 0, -1, -1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 1, 1, 1, 2, 2, 2, 2, 2,
                              2, 1, 2, 1 };
struct Op { std::string mnem; Mode mode; };
const int E_STATE = 4;
const char* const kStateNames[5] = { "mx", "mX", "Mx", "MX", "E" };

const std::vector<Op>& ops()
{
    static std::vector<Op> t;
    if (!t.empty()) return t;
    t.resize(256);
    auto op = [&](int c, const char* m, Mode md) { t[c] = { m, md }; };
    const std::pair<int, const char*> alu[] = { { 0x00, "ora" }, { 0x20, "and" }, { 0x40, "eor" }, { 0x60, "adc" },
                                                { 0x80, "sta" }, { 0xA0, "lda" }, { 0xC0, "cmp" }, { 0xE0, "sbc" } };
    for (auto& a : alu) {
        int b = a.first;
        const char* m = a.second;
        op(b + 0x01, m, INDX); op(b + 0x03, m, SR); op(b + 0x05, m, DP); op(b + 0x07, m, INDL);
        if (strcmp(m, "sta")) op(b + 0x09, m, IMM_M);
        op(b + 0x0D, m, ABS); op(b + 0x0F, m, LONG); op(b + 0x11, m, INDY); op(b + 0x12, m, IND);
        op(b + 0x13, m, SRIY); op(b + 0x15, m, DPX); op(b + 0x17, m, INDLY); op(b + 0x19, m, ABSY);
        op(b + 0x1D, m, ABSX); op(b + 0x1F, m, LONGX);
    }
    op(0x89, "bit", IMM_M);
    struct R { int acc, dp, ab, dpx, abx; const char* m; };
    const R rmw[] = { { 0x0A, 0x06, 0x0E, 0x16, 0x1E, "asl" }, { 0x2A, 0x26, 0x2E, 0x36, 0x3E, "rol" },
                      { 0x4A, 0x46, 0x4E, 0x56, 0x5E, "lsr" }, { 0x6A, 0x66, 0x6E, 0x76, 0x7E, "ror" },
                      { 0x1A, 0xE6, 0xEE, 0xF6, 0xFE, "inc" }, { 0x3A, 0xC6, 0xCE, 0xD6, 0xDE, "dec" } };
    for (auto& r : rmw) { op(r.acc, r.m, ACC); op(r.dp, r.m, DP); op(r.ab, r.m, ABS); op(r.dpx, r.m, DPX); op(r.abx, r.m, ABSX); }
    op(0x04, "tsb", DP); op(0x0C, "tsb", ABS); op(0x14, "trb", DP); op(0x1C, "trb", ABS);
    op(0x24, "bit", DP); op(0x2C, "bit", ABS); op(0x34, "bit", DPX); op(0x3C, "bit", ABSX);
    op(0xA2, "ldx", IMM_X); op(0xA6, "ldx", DP); op(0xAE, "ldx", ABS); op(0xB6, "ldx", DPY); op(0xBE, "ldx", ABSY);
    op(0xA0, "ldy", IMM_X); op(0xA4, "ldy", DP); op(0xAC, "ldy", ABS); op(0xB4, "ldy", DPX); op(0xBC, "ldy", ABSX);
    op(0x86, "stx", DP); op(0x8E, "stx", ABS); op(0x96, "stx", DPY);
    op(0x84, "sty", DP); op(0x8C, "sty", ABS); op(0x94, "sty", DPX);
    op(0x64, "stz", DP); op(0x74, "stz", DPX); op(0x9C, "stz", ABS); op(0x9E, "stz", ABSX);
    op(0xE0, "cpx", IMM_X); op(0xE4, "cpx", DP); op(0xEC, "cpx", ABS);
    op(0xC0, "cpy", IMM_X); op(0xC4, "cpy", DP); op(0xCC, "cpy", ABS);
    const std::pair<int, const char*> imp[] = {
        { 0xE8, "inx" }, { 0xC8, "iny" }, { 0xCA, "dex" }, { 0x88, "dey" }, { 0xAA, "tax" }, { 0xA8, "tay" },
        { 0x8A, "txa" }, { 0x98, "tya" }, { 0x9B, "txy" }, { 0xBB, "tyx" }, { 0xBA, "tsx" }, { 0x9A, "txs" },
        { 0x1B, "tcs" }, { 0x3B, "tsc" }, { 0x5B, "tcd" }, { 0x7B, "tdc" }, { 0xEB, "xba" },
        { 0x18, "clc" }, { 0x38, "sec" }, { 0x58, "cli" }, { 0x78, "sei" }, { 0xB8, "clv" }, { 0xD8, "cld" },
        { 0xF8, "sed" }, { 0xFB, "xce" }, { 0x48, "pha" }, { 0xDA, "phx" }, { 0x5A, "phy" }, { 0x68, "pla" },
        { 0xFA, "plx" }, { 0x7A, "ply" }, { 0x08, "php" }, { 0x28, "plp" }, { 0x8B, "phb" }, { 0x4B, "phk" },
        { 0xAB, "plb" }, { 0x0B, "phd" }, { 0x2B, "pld" }, { 0x60, "rts" }, { 0x6B, "rtl" }, { 0x40, "rti" },
        { 0xEA, "nop" }, { 0xCB, "wai" }, { 0xDB, "stp" } };
    for (auto& i : imp) op(i.first, i.second, IMP);
    op(0xC2, "rep", IMM8); op(0xE2, "sep", IMM8);
    op(0xF4, "pea", PEA); op(0xD4, "pei", PEI); op(0x62, "per", PER);
    op(0x4C, "jmp", ABS); op(0x5C, "jml", LONG); op(0x6C, "jmp", ABSIND); op(0xDC, "jml", ABSINDL);
    op(0x7C, "jmp", ABSINDX); op(0x20, "jsr", ABS); op(0xFC, "jsr", ABSINDX); op(0x22, "jsl", LONG);
    const std::pair<int, const char*> br[] = { { 0x80, "bra" }, { 0x10, "bpl" }, { 0x30, "bmi" }, { 0x50, "bvc" },
                                               { 0x70, "bvs" }, { 0x90, "bcc" }, { 0xB0, "bcs" }, { 0xD0, "bne" },
                                               { 0xF0, "beq" } };
    for (auto& b : br) op(b.first, b.second, REL);
    op(0x82, "brl", RELL);
    op(0x54, "mvn", BLK); op(0x44, "mvp", BLK);
    op(0x00, "brk", IMM8); op(0x02, "cop", IMM8);
    op(0x42, "wdm", WDM);
    return t;
}

bool m8(int st) { return st == E_STATE || (st & 2); }
bool x8(int st) { return st == E_STATE || (st & 1); }
int length(int op, int st)
{
    Mode m = ops()[op].mode;
    if (m == IMM_M) return m8(st) ? 2 : 3;
    if (m == IMM_X) return x8(st) ? 2 : 3;
    if (m == WDM) return 2;
    return 1 + kOperandBytes[m];
}
int parseState(const std::string& s)
{
    for (int i = 0; i < 5; i++)
        if (s == kStateNames[i]) return i;
    return -1;
}
int stateAfterRepSep(int st, bool sep, int v)
{
    if (st == E_STATE) return E_STATE;
    int m = (st >> 1) & 1, x = st & 1;
    if (v & 0x20) m = sep ? 1 : 0;
    if (v & 0x10) x = sep ? 1 : 0;
    return (m << 1) | x;
}

// ---------------------------------------------------------------- the cartridge
enum Mapping { LOROM, HIROM, EXHIROM };
const char* const kMappingNames[] = { "LoROM", "HiROM", "ExHiROM" };

// The enhancement chip (snes2cpp.py's Rom.chip_name, Cartridge.cpp's test):
// "" (none), the chip's name, or what the other chip is. Chipset bytes
// $03-$05 are a DSP; nearly all of them the DSP-1; the DSP-2/3/4 go by map
// mode (and maker) or title. $43 and $45 on a LoROM board with map mode $22 are the
// S-DD1. $F3 (a custom chip) on LoROM with subtype $10 (the byte before the
// header) is the Cx4. $13-$1A on LoROM ($13, $14, $15, $1A) are the Super FX.
// $32-$35 on LoROM with map mode $23 are the SA-1. $F5/$F9 with map mode
// $3A: the SPC7110; $F6 on fast LoROM: the ST010, or the ST011 (ROM size
// byte $09); $25 on fast LoROM: the OBC1; $55 with map mode $35: the S-RTC.
std::string snesChipName(int chipset, const std::string& title, bool lorom, int mode, int subtype, int romSize, int maker)
{
    if (chipset <= 0x02) return "";
    if ((chipset == 0x43 || chipset == 0x45) && lorom && (mode & ~0x10) == 0x22) return "S-DD1";
    if (chipset == 0xF3 && lorom && subtype == 0x10) return "Cx4";
    if ((chipset & 0xF0) == 0x10 && lorom) return "Super FX";
    if ((chipset & 0xF0) == 0x30 && lorom && (mode & ~0x10) == 0x23) return "SA-1";
    if ((chipset == 0xF5 || chipset == 0xF9) && mode == 0x3A) return "SPC7110";
    if (chipset == 0xF6 && lorom && mode == 0x30) return romSize == 0x09 ? "ST011" : "ST010";
    if (chipset == 0x25 && mode == 0x30) return "OBC1";
    if (chipset == 0x55 && mode == 0x35) return "S-RTC";
    if (chipset == 0xF5 && mode == 0x30) return "an ST018 chip";
    if (chipset > 0x05) return fmt("an enhancement chip (chipset byte $%02X)", chipset);
    if (title.compare(0, 14, "DUNGEON MASTER") == 0 || (chipset == 0x05 && mode == 0x20)) return "DSP-2";
    if ((title.compare(0, 2, "SD") == 0 && title.size() >= 4 && title.compare(title.size() - 2, 2, "GX") == 0)
        || (chipset == 0x05 && mode == 0x30 && maker == 0xB2))
        return "DSP-3";
    if (title.find("TOP GEAR 3000") != std::string::npos || title.find("TG3000") != std::string::npos
        || (chipset == 0x03 && mode == 0x30))
        return "DSP-4";
    return "DSP-1";
}

// The chips snes2cpp builds (snes2cpp.py's Rom.SUPPORTED)
bool snesChipSupported(const std::string& chip)
{
    static const char* const ok[] = { "", "DSP-1", "S-DD1", "Cx4", "Super FX", "SA-1", "DSP-2", "DSP-3", "DSP-4",
                                       "ST010", "ST011", "SPC7110", "OBC1", "S-RTC" };
    for (const char* c : ok)
        if (chip == c) return true;
    return false;
}

struct Rom
{
    std::vector<uint8_t> data;
    std::string sha256, title;
    Mapping mapping = LOROM;
    uint32_t header = 0x7FC0;
    int chipset = 0;
    bool fast = false;

    int score(uint32_t at) const
    {
        if (at + 0x40 > data.size()) return -100;
        const uint8_t* hd = &data[at];
        int s = 0;
        int check = hd[0x1E] | (hd[0x1F] << 8), comp = hd[0x1C] | (hd[0x1D] << 8);
        if (((check + comp) & 0xFFFF) == 0xFFFF) s += 8;
        int mode = hd[0x15] & ~0x10;
        if (at == 0x7FC0 && (mode == 0x20 || mode == 0x22 || mode == 0x23)) s += 4;   // ($22: the S-DD1, $23: the SA-1)
        if (at == 0xFFC0 && (mode == 0x21 || mode == 0x2A)) s += 4;   // ($2A: the SPC7110)
        if (at == 0x40FFC0 && mode == 0x25) s += 4;
        int reset = hd[0x3C] | (hd[0x3D] << 8);
        s += reset >= 0x8000 ? 2 : -4;
        for (int i = 0; i < 21; i++)
            if (hd[i] < 0x20 || hd[i] > 0x7E) s--;
        return s;
    }

    void detect()
    {
        int lo = score(0x7FC0), hi = score(0xFFC0), ex = score(0x40FFC0);
        if (ex > lo && ex > hi) { mapping = EXHIROM; header = 0x40FFC0; }
        else if (hi > lo) { mapping = HIROM; header = 0xFFC0; }
        else { mapping = LOROM; header = 0x7FC0; }
        const uint8_t* hd = &data[header];
        title.clear();
        for (int i = 0; i < 21; i++) title += (hd[i] >= 0x20 && hd[i] < 0x7F) ? (char)hd[i] : ' ';
        while (!title.empty() && isspace((unsigned char)title.back())) title.pop_back();
        chipset = hd[0x16];
        fast = (hd[0x15] & 0x10) != 0;
        chip = snesChipName(chipset, title, mapping == LOROM, hd[0x15], data[header - 1], hd[0x17], hd[0x1A]);
        sdd1 = chip == "S-DD1";
        superfx = chip == "Super FX";
        sa1 = chip == "SA-1";
        spc7110 = chip == "SPC7110";
    }

    std::string chip;   // "" (none), "DSP-1", "S-DD1", "Cx4", "Super FX", "SA-1", or what the other chip is
    bool sdd1 = false;
    bool superfx = false;
    bool sa1 = false;
    bool spc7110 = false;

    uint32_t mirror(uint32_t off) const
    {
        uint32_t size = (uint32_t)data.size(), base = 0, mask = 1u << 23;
        while (off >= size) {
            while (!(off & mask)) mask >>= 1;
            off -= mask;
            if (size > mask) { size -= mask; base += mask; }
            mask >>= 1;
        }
        return base + off;
    }

    // -1: not ROM that code runs from
    long offset(uint32_t addr, bool mirrors = false) const
    {
        uint32_t bank = addr >> 16, a = addr & 0xFFFF, off;
        if (bank == 0x7E || bank == 0x7F) return -1;
        if (sdd1) {
            // Cartridge.cpp's S-DD1 map as the console starts it (bank
            // registers at 0-3): $C0-$FF the ROM 64 KB a bank, $00-$3F/$80-$BF:
            // $8000-$FFFF the first 2 MB
            if (bank >= 0xC0) off = ((bank & 0x3F) << 16) | a;
            else if ((bank & 0x40) || a < 0x8000) return -1;
            else off = ((bank & 0x3F) << 15) | (a & 0x7FFF);
        } else if (sa1) {
            // Cartridge.cpp's SA-1 map as the console starts it (the Super
            // MMC's blocks at 0-3, LoROM banks not switched): $00-$3F and
            // $80-$BF:$8000-$FFFF the 4 MB in 32 KB banks, $C0-$FF in 64 KB
            // banks; I-RAM and BW-RAM aren't ROM
            if (bank >= 0xC0) off = ((bank & 0x3F) << 16) | a;
            else if ((bank & 0x40) || a < 0x8000) return -1;
            else off = ((bank & 0x80) << 14) | ((bank & 0x3F) << 15) | (a & 0x7FFF);
        } else if (spc7110) {
            // Cartridge.cpp's SPC7110 map: the program (the file's first 1 MB)
            // at $00-$0F/$80-$8F:$8000-$FFFF and $C0-$CF; the data ROM the
            // game sees through its windows isn't code
            if (bank >= 0xC0) {
                if (bank >= 0xD0) return -1;
            } else if ((bank & 0x40) || a < 0x8000 || (bank & 0x3F) >= 0x10)
                return -1;
            off = ((bank & 0x0F) << 16) | a;
        } else if (superfx) {
            // Cartridge.cpp's Super FX map: $00-$3F/$80-$BF:$8000-$FFFF LoROM,
            // $40-$5F/$C0-$DF the ROM in 64 KB banks; the rest isn't ROM
            if (a < 0x8000) return -1;
            if (bank & 0x40) {
                if (bank & 0x20) return -1;
                off = ((bank & 0x1F) << 16) | a;
            } else
                off = ((bank & 0x3F) << 15) | (a & 0x7FFF);
        } else if (mapping == LOROM) {
            if (a < 0x8000) return -1;
            off = ((bank & 0x7F) << 15) | (a & 0x7FFF);
        } else if (bank >= 0xC0 || ((bank & 0x7F) >= 0x40 && (bank & 0x7F) < 0x7E) || a >= 0x8000) {
            off = ((bank & 0x3F) << 16) | a;
            if (mapping == EXHIROM && !(bank & 0x80)) off |= 0x400000;
        } else
            return -1;
        if (off < data.size()) return off;
        return mirrors ? (long)mirror(off) : -1;
    }
    // A guessed pointer (a table's) that can be a code address. On the
    // S-DD1, $C0-$FF:$0000-$7FFF is ROM too, but a guess read on into data
    // there reaches every bank, so guesses stay at $8000 and up, as in LoROM
    // (snes2cpp.py's guess_ok)
    bool guessOk(uint32_t addr) const { return offset(addr) >= 0 && (!(sdd1 || sa1) || (addr & 0xFFFF) >= 0x8000); }
    int byte(uint32_t addr) const
    {
        long o = offset(addr, true);
        return o < 0 ? -1 : data[o];
    }
    int word(uint32_t addr) const
    {
        int lo = byte(addr), hi = byte((addr & 0xFF0000) | ((addr + 1) & 0xFFFF));
        return lo < 0 || hi < 0 ? -1 : lo | (hi << 8);
    }
    int vector(uint32_t at) const { return data[header + at - 0xFFC0] | (data[header + at - 0xFFC0 + 1] << 8); }
};

bool loadRom(const std::string& path, std::vector<uint8_t>& d)
{
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return false;
    d.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    if (d.size() % 1024 == 512) d.erase(d.begin(), d.begin() + 512);
    return true;
}

// ---------------------------------------------------------------- finding the code
enum Kind { K_FALL, K_DYN, K_JUMP, K_CALL, K_INDIRECT, K_RET, K_EXIT };

struct Insn
{
    uint32_t addr;
    int op, state, len;
    std::vector<int> operands;
    std::vector<std::pair<uint32_t, int>> succ;
    Kind kind = K_FALL;
    bool hasCalls = false;
    long callTarget = -1;        // -1: none (jsr (abs,x))
    int callState = 0;
    uint32_t callRet = 0;
    bool ram = false;
};

typedef std::pair<uint32_t, int> Key;   // (24-bit address, state)

int pushes(const std::string& m, int st)
{
    if (m == "pha") return m8(st) ? 1 : 2;
    if (m == "phx" || m == "phy") return x8(st) ? 1 : 2;
    if (m == "php" || m == "phb" || m == "phk") return 1;
    if (m == "phd" || m == "pea" || m == "pei" || m == "per") return 2;
    if (m == "pla") return -(m8(st) ? 1 : 2);
    if (m == "plx" || m == "ply") return -(x8(st) ? 1 : 2);
    if (m == "plp" || m == "plb") return -1;
    if (m == "pld") return -2;
    if (m == "txs" || m == "tcs") return 1000;   // sets S: none
    return 0;
}

struct Summary
{
    std::set<int> states;
    bool eats = false;
    std::set<int> jumps;
};

struct Analysis
{
    const Rom& rom;
    std::map<Key, std::unique_ptr<Insn>> insns;
    std::vector<Key> work;
    std::set<Key> entries;
    std::map<Key, int> phpHint;    // -1: None
    std::vector<Insn*> callSites;
    int tables = 0, inlineTables = 0;
    std::set<uint32_t> inlineDone;
    std::vector<std::string> notes;

    explicit Analysis(const Rom& r) : rom(r) {}

    void add(uint32_t addr, int st, int hint = -1)
    {
        Key k(addr, st);
        if (insns.count(k) || rom.offset(addr) < 0) return;
        if (!phpHint.count(k)) {
            phpHint[k] = hint;
            work.push_back(k);
        }
    }
    void seed(uint32_t addr, int st)
    {
        entries.insert(Key(addr, st));
        add(addr, st);
    }

    std::unique_ptr<Insn> decode(uint32_t addr, int st)
    {
        int op = rom.byte(addr);
        if (op < 0) return nullptr;
        int n = length(op, st);
        if ((addr & 0xFFFF) + n > 0x10000) return nullptr;
        std::unique_ptr<Insn> i(new Insn);
        i->addr = addr; i->op = op; i->state = st; i->len = n;
        for (int k = 1; k < n; k++) {
            int b = rom.byte(addr + k);
            if (b < 0) return nullptr;
            i->operands.push_back(b);
        }
        return i;
    }

    void run()
    {
        while (!work.empty()) {
            Key k = work.back();
            work.pop_back();
            if (insns.count(k)) continue;
            std::unique_ptr<Insn> ins = decode(k.first, k.second);
            if (!ins) continue;
            Insn* p = ins.get();
            insns[k] = std::move(ins);
            auto hi = phpHint.find(k);
            follow(*p, hi == phpHint.end() ? -1 : hi->second);
        }
    }

    void follow(Insn& ins, int hint)
    {
        const Op& o = ops()[ins.op];
        const std::string& mnem = o.mnem;
        Mode mode = o.mode;
        int st = ins.state;
        uint32_t bank = ins.addr >> 16, pc = ins.addr & 0xFFFF;
        uint32_t nxt = bank << 16 | ((pc + ins.len) & 0xFFFF);
        const std::vector<int>& op = ins.operands;
        auto go = [&](uint32_t a, int s, int hh) { ins.succ.push_back(Key(a, s)); add(a, s, hh); };
        auto rel8 = [](int v) { return v & 0x80 ? v - 256 : v; };

        if (mnem == "rep" || mnem == "sep")
            go(nxt, stateAfterRepSep(st, mnem == "sep", op[0]), hint);
        else if (mnem == "php")
            go(nxt, st, st);
        else if (mnem == "plp") {
            ins.kind = K_DYN;
            go(nxt, hint >= 0 ? hint : st, -1);
        } else if (mnem == "xce") {
            ins.kind = K_DYN;
            int carry = -1;
            if (pc) {
                auto prev = insns.find(Key(ins.addr - 1, st));
                if (prev != insns.end()) {
                    const std::string& pm = ops()[prev->second->op].mnem;
                    if (pm == "clc" || pm == "sec") carry = pm == "sec";
                }
            }
            std::vector<int> after;
            if (st == E_STATE) after = carry == 1 ? std::vector<int>{ E_STATE } : carry == 0 ? std::vector<int>{ 3 } : std::vector<int>{ 3, E_STATE };
            else after = carry == 1 ? std::vector<int>{ E_STATE } : carry == 0 ? std::vector<int>{ st } : std::vector<int>{ st, E_STATE };
            for (int s : after) go(nxt, s, hint);
        } else if (mnem == "bra" || mnem == "brl" || (mnem == "jmp" && mode == ABS)) {
            ins.kind = K_JUMP;
            uint32_t t;
            if (mode == ABS) t = op[0] | (op[1] << 8);
            else if (mode == REL) t = (pc + 2 + rel8(op[0])) & 0xFFFF;
            else t = (pc + 3 + (op[0] | (op[1] << 8))) & 0xFFFF;
            go(bank << 16 | t, st, hint);
        } else if (mode == REL) {
            uint32_t t = (pc + 2 + rel8(op[0])) & 0xFFFF;
            go(bank << 16 | t, st, hint);
            go(nxt, st, hint);
        } else if (mnem == "jml" && mode == LONG) {
            ins.kind = K_JUMP;
            go(op[0] | (op[1] << 8) | (op[2] << 16), st, hint);
        } else if (mnem == "jsr" && mode == ABS) {
            ins.kind = K_CALL;
            uint32_t t = bank << 16 | op[0] | (op[1] << 8);
            ins.hasCalls = true; ins.callTarget = t; ins.callState = st; ins.callRet = nxt;
            callSites.push_back(&ins);
            go(t, st, -1);
        } else if (mnem == "jsl") {
            ins.kind = K_CALL;
            uint32_t t = op[0] | (op[1] << 8) | (op[2] << 16);
            ins.hasCalls = true; ins.callTarget = t; ins.callState = st; ins.callRet = nxt;
            callSites.push_back(&ins);
            go(t, st, -1);
        } else if (mode == ABSINDX) {
            ins.kind = K_INDIRECT;
            for (uint32_t t : jumpTable(bank, op[0] | (op[1] << 8))) go(t, st, mnem == "jsr" ? -1 : hint);
            if (mnem == "jsr") {
                ins.kind = K_CALL;
                ins.hasCalls = true; ins.callTarget = -1; ins.callState = st; ins.callRet = nxt;
                callSites.push_back(&ins);
            }
        } else if (mnem == "rts" || mnem == "rtl")
            ins.kind = K_RET;
        else if (mnem == "rti" || mnem == "brk" || mnem == "cop" || mnem == "wai" || mnem == "stp" ||
                 mode == ABSIND || mode == ABSINDL) {
            ins.kind = K_EXIT;
            if (mnem == "wai") go(nxt, st, hint);
        } else
            go(nxt, st, hint);
    }

    std::vector<uint32_t> jumpTable(uint32_t bank, uint32_t at)
    {
        std::vector<uint32_t> out;
        for (int i = 0; i < 128; i++) {
            uint32_t a = bank << 16 | ((at + 2 * i) & 0xFFFF);
            int w = rom.word(a);
            if (w < 0 || rom.offset(bank << 16 | w) < 0) break;
            if (rom.mapping == LOROM && w < 0x8000) break;   // (S-DD1 too: see guessOk)
            out.push_back(bank << 16 | w);
        }
        if (!out.empty()) tables++;
        return out;
    }

    std::vector<uint32_t> inlineTable(uint32_t at)
    {
        uint32_t bank = at >> 16;
        std::vector<uint32_t> shrt, lng;
        for (int i = 0; i < 64; i++) {
            int w = rom.word(bank << 16 | ((at + 2 * i) & 0xFFFF));
            if (w < 0 || !rom.guessOk(bank << 16 | w)) break;
            shrt.push_back(bank << 16 | w);
        }
        for (int i = 0; i < 64; i++) {
            uint32_t a = bank << 16 | ((at + 3 * i) & 0xFFFF);
            int w = rom.word(a), b = rom.byte(bank << 16 | ((at + 3 * i + 2) & 0xFFFF));
            if (w < 0 || b < 0 || !rom.guessOk((uint32_t)b << 16 | w)) break;
            lng.push_back((uint32_t)b << 16 | w);
        }
        std::vector<uint32_t> out = lng.size() > shrt.size() ? lng : shrt;
        if (!out.empty()) inlineTables++;
        return out;
    }

    const Summary& summary(uint32_t target, int st, std::map<Key, Summary>& memo, std::set<Key>& active)
    {
        Key key(target, st);
        auto m = memo.find(key);
        if (m != memo.end()) return m->second;
        static const Summary empty;
        if (active.count(key)) return empty;
        active.insert(key);
        Summary res;
        std::set<Key> seen;
        const long long NONE = 1LL << 40;
        std::vector<std::pair<Key, long long>> stack{ { key, 0 } };
        while (!stack.empty()) {
            Key k = stack.back().first;
            long long depth = stack.back().second;
            stack.pop_back();
            if (seen.count(k)) continue;
            seen.insert(k);
            auto it = insns.find(k);
            if (it == insns.end()) continue;
            Insn& ins = *it->second;
            const Op& o = ops()[ins.op];
            if (depth != NONE) {
                int d = pushes(o.mnem, ins.state);
                depth = d == 1000 ? NONE : depth + d;
                if (depth != NONE && depth < 0) { res.eats = true; depth = NONE; }
            }
            if (ins.kind == K_RET) {
                if (depth == 0 || depth == NONE) res.states.insert(ins.state);
                continue;
            }
            if ((ins.kind == K_EXIT || ins.kind == K_INDIRECT) && (o.mode == ABSIND || o.mode == ABSINDL || o.mode == ABSINDX))
                res.jumps.insert(ins.state);
            if (ins.kind == K_CALL && ins.callTarget >= 0) {
                Summary sub = summary((uint32_t)ins.callTarget, ins.callState, memo, active);
                if (!sub.eats) {
                    std::set<int> rs = sub.states.empty() ? std::set<int>{ ins.callState } : sub.states;
                    for (int s : rs) stack.push_back({ Key(ins.callRet, s), depth });
                }
                continue;
            }
            if (ins.kind == K_CALL) {
                stack.push_back({ Key(ins.callRet, ins.state), depth });
                continue;
            }
            for (const Key& a : ins.succ) stack.push_back({ a, depth });
        }
        active.erase(key);
        return memo[key] = res;
    }

    bool returns()
    {
        std::map<Key, Summary> memo;
        size_t before = insns.size();
        for (Insn* ins : callSites) {
            std::set<int> rs, jumps;
            bool eats = false;
            int s = ins->callState;
            uint32_t ret = ins->callRet;
            if (ins->callTarget < 0) rs = { s };
            else {
                std::set<Key> active;
                Summary sm = summary((uint32_t)ins->callTarget, s, memo, active);
                rs = sm.states; eats = sm.eats; jumps = sm.jumps;
                if (rs.empty()) rs = { s };
            }
            if (eats && !entries.count(Key(ret, s))) {
                if (!inlineDone.count(ins->addr)) {
                    inlineDone.insert(ins->addr);
                    std::set<int> xs = jumps.empty() ? std::set<int>{ s } : jumps;
                    for (int x : xs)
                        for (uint32_t tgt : inlineTable(ret)) add(tgt, x);
                }
                continue;
            }
            auto hi = phpHint.find(Key(ins->addr, ins->state));
            int hint = hi == phpHint.end() ? -1 : hi->second;
            for (int x : rs) {
                Key rk(ret, x);
                if (std::find(ins->succ.begin(), ins->succ.end(), rk) == ins->succ.end()) ins->succ.push_back(rk);
                add(ret, x, hint);
            }
        }
        run();
        return insns.size() != before;
    }

    void solve()
    {
        run();
        int rounds = 0;
        while (returns() && rounds < 50) rounds++;
    }

    // ---- code in RAM ("R" lines)
    struct RamCode
    {
        uint32_t entry; int state; uint64_t hash;
        std::vector<std::pair<uint32_t, uint32_t>> runs;
        std::vector<std::unique_ptr<Insn>> insns;
    };
    std::vector<RamCode> ram;
    std::set<std::tuple<uint32_t, int, uint64_t>> ramKeys;
};

// ---------------------------------------------------------------- emit65816.py
struct Flow
{
    uint32_t bank;
    std::set<std::pair<uint32_t, int>> here;   // (pc, state)
    bool moves = false;                         // an S-DD1 game (snes2cpp.py's BankFlow.moves)

    std::string label(uint32_t pc, int st) const { return fmt("L_%04X_%d", pc, st); }
    std::string go(uint32_t pc, int st) const
    {
        if (here.count({ pc, st })) return "goto " + label(pc, st) + ";";
        return fmt("{ r.PC = 0x%04x; return true; }", pc);
    }
    std::string lng(uint32_t b, uint32_t pc, int st) const
    {
        if (b == bank && moves)
            return fmt("{ r.PB = 0x%02x; if (e.cartridge().codeBank(0x%02x) == 0x%02x) ", b, b, b) + go(pc, st)
                 + fmt(" else { r.PC = 0x%04x; return true; } }", pc);
        if (b == bank) return go(pc, st);
        return fmt("{ r.PB = 0x%02x; r.PC = 0x%04x; return true; }", b, pc);
    }
    std::string dispatch(int st) const { return fmt("key = ((uint32_t)r.PC << 3) | %d; ran = true; goto dispatch;", st); }
    std::string dispatchDynamic() const { return "key = s2c::keyOf(r); ran = true; goto dispatch;"; }
    std::string dispatchLong(int st) const
    {
        if (moves)
            return fmt("if (r.PB == 0x%02x && e.cartridge().codeBank(0x%02x) == 0x%02x) { ", bank, bank, bank) + dispatch(st)
                 + " } return true;";
        return fmt("if (r.PB == 0x%02x) { ", bank) + dispatch(st) + " } return true;";
    }
    std::string leave() const { return "return true;"; }
};

struct Gen
{
    bool fast;
    std::vector<std::string> lines;
    int nf = 0, nio = 0, last = 0;
    void F(int v) { nf++; last = v; }
    void IO(int n = 1) { nio += n; }
    void flush()
    {
        if (nf) lines.push_back(fmt("%s(%d, %d, %s);", fast ? "FETCHF" : "FETCH", nf, nio, h(last).c_str()));
        else if (nio == 1) lines.push_back("IO();");
        else if (nio) lines.push_back(fmt("IOS(%d);", nio));
        nf = nio = 0;
    }
    void s(const std::string& stmt) { flush(); lines.push_back(stmt); }
};

// Returns the lines; fall: (pc, state) it falls through to, or pc -1
std::vector<std::string> emitInsn(const Insn& ins, const Flow& flow, std::pair<long, int>& fallOut)
{
    int op = ins.op, st = ins.state;
    const std::string& mnem = ops()[op].mnem;
    Mode mode = ops()[op].mode;
    bool E = st == E_STATE, M8 = m8(st), X8 = x8(st);
    uint32_t bank = ins.addr >> 16, pc = ins.addr & 0xFFFF;
    const std::vector<int>& o = ins.operands;
    int n = length(op, st);
    uint32_t nxt = (pc + n) & 0xFFFF;
    Gen g;
    g.fast = bank >= 0x80 && !ins.ram;
    std::string Es = E ? "true" : "false", Mt = M8 ? "true" : "false", Xt = X8 ? "true" : "false";
    std::pair<long, int> fall(nxt, st);
    g.F(op);
    auto o8 = [&]() { g.F(o[0]); return o[0]; };
    auto o16 = [&]() { g.F(o[0]); g.F(o[1]); return o[0] | (o[1] << 8); };
    auto o24 = [&]() { g.F(o[0]); g.F(o[1]); g.F(o[2]); return o[0] | (o[1] << 8) | (o[2] << 16); };
    auto dlIo = [&]() { g.s("if (r.D & 0xFF) IO();"); };
    auto ea = [&](Mode m, bool write) -> bool {
        if (m == DP) {
            int v = o8(); dlIo(); g.s("a = s2c::dp<" + Es + ">(r, " + h(v) + ");");
        } else if (m == DPX || m == DPY) {
            int v = o8(); dlIo(); g.IO();
            g.s("a = s2c::dp<" + Es + ">(r, " + h(v) + " + r." + (m == DPX ? "X" : "Y") + ");");
        } else if (m == IND) {
            int v = o8(); dlIo();
            g.s("p = RD(s2c::dp<" + Es + ">(r, " + h(v) + "));");
            g.s("p |= RD(s2c::dp<" + Es + ">(r, " + h(v + 1) + ")) << 8;");
            g.s("a = ((uint32_t)r.DB << 16) | p;");
        } else if (m == INDX) {
            int v = o8(); dlIo(); g.IO();
            g.s("p = RD(s2c::dp<" + Es + ">(r, " + h(v) + " + r.X));");
            g.s("p |= RD(s2c::dp<" + Es + ">(r, " + h(v + 1) + " + r.X)) << 8;");
            g.s("a = ((uint32_t)r.DB << 16) | p;");
        } else if (m == INDY) {
            int v = o8(); dlIo();
            g.s("p = RD(s2c::dp<" + Es + ">(r, " + h(v) + "));");
            g.s("p |= RD(s2c::dp<" + Es + ">(r, " + h(v + 1) + ")) << 8;");
            if (write || !X8) g.IO();
            else g.s("if ((p ^ (p + r.Y)) & 0xFF00) IO();");
            g.s("a = ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;");
        } else if (m == INDL || m == INDLY) {
            int v = o8(); dlIo();
            g.s("p = RD((r.D + " + h(v) + ") & 0xFFFF);");
            g.s("p |= RD((r.D + " + h(v + 1) + ") & 0xFFFF) << 8;");
            g.s("p |= (uint32_t)RD((r.D + " + h(v + 2) + ") & 0xFFFF) << 16;");
            g.s(m == INDLY ? "a = (p + r.Y) & 0xFFFFFF;" : "a = p;");
        } else if (m == ABS) {
            int v = o16(); g.s("a = ((uint32_t)r.DB << 16) | " + h(v) + ";");
        } else if (m == ABSX || m == ABSY) {
            int v = o16();
            std::string i = m == ABSX ? "r.X" : "r.Y";
            if (write || !X8) g.IO();
            else g.s("if ((" + h(v) + "u ^ (" + h(v) + "u + " + i + ")) & 0xFF00) IO();");
            g.s("a = ((((uint32_t)r.DB << 16) | " + h(v) + ") + " + i + ") & 0xFFFFFF;");
        } else if (m == LONG || m == LONGX) {
            int v = o24();
            g.s(m == LONGX ? "a = (" + h(v) + " + r.X) & 0xFFFFFF;" : "a = " + h(v) + ";");
        } else if (m == SR) {
            int v = o8(); g.IO(); g.s("a = (r.S + " + h(v) + ") & 0xFFFF;");
        } else if (m == SRIY) {
            int v = o8(); g.IO();
            g.s("p = RD((r.S + " + h(v) + ") & 0xFFFF);");
            g.s("p |= RD((r.S + " + h(v + 1) + ") & 0xFFFF) << 8;");
            g.IO();
            g.s("a = ((((uint32_t)r.DB << 16) | p) + r.Y) & 0xFFFFFF;");
        } else
            throw ConvertError(fmt("no ea for mode %d", (int)m));
        return m == DP || m == DPX || m == DPY || m == SR;
    };
    auto nxtOf = [](bool b0) { return std::string(b0 ? "s2c::next0(a)" : "s2c::next24(a)"); };
    auto ld = [&](Mode m, bool w8) -> std::string {
        if (m == IMM_M || m == IMM_X) return h(w8 ? o8() : o16());
        bool b0 = ea(m, false);
        g.s("v = RD(a);");
        if (!w8) g.s("v |= RD(" + nxtOf(b0) + ") << 8;");
        return "v";
    };
    auto st_ = [&](Mode m, const std::string& val, bool w8) {
        bool b0 = ea(m, true);
        g.s("WR(a, (" + val + ") & 0xFF);");
        if (!w8) g.s("WR(" + nxtOf(b0) + ", (" + val + ") >> 8);");
    };
    auto rmw = [&](Mode m, const std::string& fn) {
        if (m == ACC) {
            g.IO();
            std::string src = M8 ? "(r.A & 0xFF)" : "r.A";
            g.s("s2c::setA<" + Mt + ">(r, s2c::" + fn + "<" + Mt + ">(r, " + src + "));");
            return;
        }
        bool b0 = ea(m, true);
        g.s("v = RD(a);");
        if (!M8) g.s("v |= RD(" + nxtOf(b0) + ") << 8;");
        g.IO();
        g.s("v = s2c::" + fn + "<" + Mt + ">(r, v);");
        if (!M8) g.s("WR(" + nxtOf(b0) + ", v >> 8);");
        g.s("WR(a, v & 0xFF);");
    };
    auto idx = [&](const std::string& e) { return X8 ? "(uint16_t)((" + e + ") & 0xFF)" : "(uint16_t)(" + e + ")"; };
    auto push = [&](const std::string& v) { g.s("s2c::push<" + Es + ">(r, bus, " + v + ");"); };
    std::string pullExpr = "s2c::pull<" + Es + ">(r, bus)";
    auto pushN = [&](const std::string& v) { g.s("s2c::pushN(r, bus, " + v + ");"); };
    auto fixS = [&]() { if (E) g.s("s2c::fixS<true>(r);"); };

    std::vector<std::string> tail;
    static const std::map<std::string, std::string> ALU = { { "ora", "opORA" }, { "and", "opAND" }, { "eor", "opEOR" },
                                                            { "adc", "opADC" }, { "lda", "opLDA" }, { "sbc", "opSBC" } };
    static const std::map<std::string, std::string> RMW = { { "asl", "opASL" }, { "rol", "opROL" }, { "lsr", "opLSR" },
                                                            { "ror", "opROR" }, { "inc", "opINC" }, { "dec", "opDEC" },
                                                            { "tsb", "opTSB" }, { "trb", "opTRB" } };
    static const std::map<std::string, std::string> BR = {
        { "bra", "true" }, { "bpl", "!(r.P & s2c::FN)" }, { "bmi", "(r.P & s2c::FN)" }, { "bvc", "!(r.P & s2c::FV)" },
        { "bvs", "(r.P & s2c::FV)" }, { "bcc", "!(r.P & s2c::FC)" }, { "bcs", "(r.P & s2c::FC)" },
        { "bne", "!(r.P & s2c::FZ)" }, { "beq", "(r.P & s2c::FZ)" } };
    auto noFall = [&]() { fall = { -1, 0 }; };

    if (ALU.count(mnem)) {
        std::string v = ld(mode, M8);
        g.s("s2c::" + ALU.at(mnem) + "<" + Mt + ">(r, " + v + ");");
    } else if (mnem == "cmp") {
        std::string v = ld(mode, M8);
        g.s("s2c::opCMP<" + Mt + ">(r, r.A, " + v + ");");
    } else if (mnem == "sta")
        st_(mode, "r.A", M8);
    else if (mnem == "bit") {
        std::string v = ld(mode, M8);
        g.s("s2c::opBIT<" + Mt + ", " + (mode == IMM_M ? "true" : "false") + ">(r, " + v + ");");
    } else if (RMW.count(mnem))
        rmw(mode, RMW.at(mnem));
    else if (mnem == "ldx" || mnem == "ldy") {
        std::string reg = mnem == "ldx" ? "X" : "Y";
        std::string v = ld(mode, X8);
        g.s("r." + reg + " = " + v + "; s2c::nz<" + Xt + ">(r, r." + reg + ");");
    } else if (mnem == "stx" || mnem == "sty")
        st_(mode, mnem == "stx" ? "r.X" : "r.Y", X8);
    else if (mnem == "stz")
        st_(mode, "0", M8);
    else if (mnem == "cpx" || mnem == "cpy") {
        std::string v = ld(mode, X8);
        g.s("s2c::opCMP<" + Xt + ">(r, r." + (mnem == "cpx" ? "X" : "Y") + ", " + v + ");");
    } else if (mnem == "inx" || mnem == "iny" || mnem == "dex" || mnem == "dey") {
        std::string reg = (mnem == "inx" || mnem == "dex") ? "X" : "Y";
        std::string d = (mnem == "inx" || mnem == "iny") ? "+ 1" : "- 1";
        g.IO();
        g.s("r." + reg + " = " + idx("r." + reg + " " + d) + "; s2c::nz<" + Xt + ">(r, r." + reg + ");");
    } else if (mnem == "tax" || mnem == "tay" || mnem == "txy" || mnem == "tyx" || mnem == "tsx") {
        static const std::map<std::string, std::pair<std::string, std::string>> t = {
            { "tax", { "X", "A" } }, { "tay", { "Y", "A" } }, { "txy", { "Y", "X" } }, { "tyx", { "X", "Y" } },
            { "tsx", { "X", "S" } } };
        const auto& ds = t.at(mnem);
        g.IO();
        g.s("r." + ds.first + " = " + idx("r." + ds.second) + "; s2c::nz<" + Xt + ">(r, r." + ds.first + ");");
    } else if (mnem == "txa" || mnem == "tya") {
        g.IO();
        g.s("s2c::setA<" + Mt + ">(r, r." + (mnem == "txa" ? "X" : "Y") + "); s2c::nz<" + Mt + ">(r, r.A);");
    } else if (mnem == "txs" || mnem == "tcs") {
        std::string src = mnem == "txs" ? "X" : "A";
        g.IO();
        g.s(E ? "r.S = (uint16_t)(0x0100 | (r." + src + " & 0xFF));" : "r.S = r." + src + ";");
    } else if (mnem == "tsc") { g.IO(); g.s("r.A = r.S; s2c::nz16(r, r.A);"); }
    else if (mnem == "tcd") { g.IO(); g.s("r.D = r.A; s2c::nz16(r, r.D);"); }
    else if (mnem == "tdc") { g.IO(); g.s("r.A = r.D; s2c::nz16(r, r.A);"); }
    else if (mnem == "xba") { g.IO(2); g.s("r.A = (uint16_t)((r.A >> 8) | (r.A << 8)); s2c::nz8(r, r.A);"); }
    else if (mnem == "clc" || mnem == "sec" || mnem == "cli" || mnem == "sei" || mnem == "clv" || mnem == "cld" || mnem == "sed") {
        static const std::map<std::string, std::string> f = {
            { "clc", "r.P &= ~s2c::FC;" }, { "sec", "r.P |= s2c::FC;" }, { "cli", "r.P &= ~s2c::FI; IRQCHK();" },
            { "sei", "r.P |= s2c::FI;" }, { "clv", "r.P &= ~s2c::FV;" }, { "cld", "r.P &= ~s2c::FD;" },
            { "sed", "r.P |= s2c::FD;" } };
        g.IO();
        g.s(f.at(mnem));
    } else if (mnem == "rep" || mnem == "sep") {
        int v = o8(); g.IO();
        if (mnem == "rep") g.s("r.P &= (uint8_t)~" + h(v) + "; s2c::flagsChanged(r);" + (v & 0x04 ? " IRQCHK();" : ""));
        else g.s("r.P |= " + h(v) + "; s2c::flagsChanged(r);");
        fall = { nxt, stateAfterRepSep(st, mnem == "sep", v) };
    } else if (mnem == "xce") {
        g.IO();
        g.s("t = r.P & s2c::FC;");
        g.s(E ? "r.P = (r.P | s2c::FC);" : "r.P = (r.P & ~s2c::FC);");
        g.s("r.E = t != 0; s2c::flagsChanged(r);");
        g.s("r.PC = " + h(nxt) + ";");
        tail.push_back(flow.dispatchDynamic());
        noFall();
    } else if (mnem == "pha" || mnem == "phx" || mnem == "phy") {
        std::string reg = mnem == "pha" ? "A" : mnem == "phx" ? "X" : "Y";
        bool w8 = mnem == "pha" ? M8 : X8;
        g.IO();
        if (w8) push("r." + reg + " & 0xFF");
        else { push("r." + reg + " >> 8"); push("r." + reg + " & 0xFF"); }
    } else if (mnem == "pla") {
        g.IO(2);
        if (M8) g.s("s2c::setA<true>(r, " + pullExpr + ");");
        else { g.s("v = " + pullExpr + ";"); g.s("r.A = v | (" + pullExpr + " << 8);"); }
        g.s("s2c::nz<" + Mt + ">(r, r.A);");
    } else if (mnem == "plx" || mnem == "ply") {
        std::string reg = mnem == "plx" ? "X" : "Y";
        g.IO(2);
        if (X8) g.s("r." + reg + " = " + pullExpr + ";");
        else { g.s("v = " + pullExpr + ";"); g.s("r." + reg + " = v | (" + pullExpr + " << 8);"); }
        g.s("s2c::nz<" + Xt + ">(r, r." + reg + ");");
    } else if (mnem == "php") { g.IO(); push("r.P"); }
    else if (mnem == "plp") {
        g.IO(2);
        g.s("r.P = " + pullExpr + "; s2c::flagsChanged(r); IRQCHK();");
        g.s("r.PC = " + h(nxt) + ";");
        tail.push_back(flow.dispatchDynamic());
        noFall();
    } else if (mnem == "phb") { g.IO(); pushN("r.DB"); fixS(); }
    else if (mnem == "phk") { g.IO(); pushN("r.PB"); fixS(); }
    else if (mnem == "plb") { g.IO(2); g.s("r.DB = s2c::pullN(r, bus);"); fixS(); g.s("s2c::nz8(r, r.DB);"); }
    else if (mnem == "phd") { g.IO(); pushN("r.D >> 8"); pushN("r.D & 0xFF"); fixS(); }
    else if (mnem == "pld") {
        g.IO(2); g.s("v = s2c::pullN(r, bus);"); g.s("r.D = v | (s2c::pullN(r, bus) << 8);"); fixS();
        g.s("s2c::nz16(r, r.D);");
    } else if (mnem == "pea") { int v = o16(); pushN(h(v >> 8)); pushN(h(v & 0xFF)); fixS(); }
    else if (mnem == "pei") {
        int v = o8(); dlIo();
        g.s("v = RD((r.D + " + h(v) + ") & 0xFFFF);");
        g.s("v |= RD((r.D + " + h(v + 1) + ") & 0xFFFF) << 8;");
        pushN("v >> 8"); pushN("v & 0xFF"); fixS();
    } else if (mnem == "per") {
        int v = o16(); g.IO();
        v = (v + nxt) & 0xFFFF;
        pushN(h(v >> 8)); pushN(h(v & 0xFF)); fixS();
    } else if (mnem == "jmp" && mode == ABS) {
        int v = o16(); g.flush(); tail.push_back(flow.go(v, st)); noFall();
    } else if (mnem == "jml" && mode == LONG) {
        int v = o24(); g.flush(); tail.push_back(flow.lng(v >> 16, v & 0xFFFF, st)); noFall();
    } else if (mnem == "jmp" && mode == ABSIND) {
        int v = o16();
        g.s("t = RD(" + h(v) + ");");
        g.s("t |= RD(" + h((v + 1) & 0xFFFF) + ") << 8;");
        g.s("r.PC = (uint16_t)t;");
        tail.push_back(flow.dispatch(st)); noFall();
    } else if (mnem == "jml" && mode == ABSINDL) {
        int v = o16();
        g.s("t = RD(" + h(v) + ");");
        g.s("t |= RD(" + h((v + 1) & 0xFFFF) + ") << 8;");
        g.s("r.PB = RD(" + h((v + 2) & 0xFFFF) + "); r.PC = (uint16_t)t;");
        tail.push_back(flow.dispatchLong(st)); noFall();
    } else if (mnem == "jmp" && mode == ABSINDX) {
        int v = o16(); g.IO();
        g.s("t = RD((uint32_t)r.PB << 16 | (uint16_t)(" + h(v) + " + r.X));");
        g.s("t |= RD((uint32_t)r.PB << 16 | (uint16_t)(" + h(v + 1) + " + r.X)) << 8;");
        g.s("r.PC = (uint16_t)t;");
        tail.push_back(flow.dispatch(st)); noFall();
    } else if (mnem == "jsr" && mode == ABS) {
        int v = o16(); g.IO();
        int ret = (pc + 2) & 0xFFFF;
        push(h(ret >> 8)); push(h(ret & 0xFF));
        g.flush();
        tail.push_back(flow.go(v, st)); noFall();
    } else if (mnem == "jsr" && mode == ABSINDX) {
        g.F(o[0]);
        int ret = (pc + 2) & 0xFFFF;
        pushN(h(ret >> 8)); pushN(h(ret & 0xFF));
        g.F(o[1]); g.IO();
        int v = o[0] | (o[1] << 8);
        g.s("t = RD((uint32_t)r.PB << 16 | (uint16_t)(" + h(v) + " + r.X));");
        g.s("t |= RD((uint32_t)r.PB << 16 | (uint16_t)(" + h(v + 1) + " + r.X)) << 8;");
        g.s("r.PC = (uint16_t)t;");
        fixS();
        tail.push_back(flow.dispatch(st)); noFall();
    } else if (mnem == "jsl") {
        g.F(o[0]); g.F(o[1]);
        pushN("r.PB"); g.IO();
        g.F(o[2]);
        int ret = (pc + 3) & 0xFFFF;
        pushN(h(ret >> 8)); pushN(h(ret & 0xFF));
        g.s("r.PB = " + h(o[2]) + ";");
        fixS();
        g.flush();
        tail.push_back(flow.lng(o[2], o[0] | (o[1] << 8), st)); noFall();
    } else if (mnem == "rts") {
        g.IO(2);
        g.s("t = " + pullExpr + ";");
        g.s("t |= " + pullExpr + " << 8;");
        g.IO();
        g.s("r.PC = (uint16_t)(t + 1);");
        tail.push_back(flow.dispatch(st)); noFall();
    } else if (mnem == "rtl") {
        g.IO(2);
        g.s("t = s2c::pullN(r, bus);");
        g.s("t |= s2c::pullN(r, bus) << 8;");
        g.s("r.PB = s2c::pullN(r, bus); r.PC = (uint16_t)(t + 1);");
        fixS();
        tail.push_back(flow.dispatchLong(st)); noFall();
    } else if (mnem == "rti") {
        g.IO(2);
        g.s("r.P = " + pullExpr + "; s2c::flagsChanged(r);");
        g.s("t = " + pullExpr + ";");
        g.s("t |= " + pullExpr + " << 8; r.PC = (uint16_t)t;");
        if (!E) g.s("r.PB = " + pullExpr + ";");
        g.s("IRQCHK();");
        tail.push_back(flow.leave()); noFall();
    } else if (BR.count(mnem)) {
        int rel = o[0];
        g.F(rel);
        uint32_t t = (nxt + (rel & 0x80 ? rel - 256 : rel)) & 0xFFFF;
        int extra = 1 + (E && ((t ^ nxt) & 0xFF00) ? 1 : 0);
        if (mnem == "bra") {
            g.IO(extra);
            g.flush();
            tail.push_back(flow.go(t, st)); noFall();
        } else {
            g.flush();
            g.lines.push_back("if (" + BR.at(mnem) + ") { " + (extra == 1 ? "IO();" : "IOS(2);") + " " + flow.go(t, st) + " }");
        }
    } else if (mnem == "brl") {
        int d = o16(); g.IO();
        uint32_t t = (nxt + d) & 0xFFFF;
        g.flush();
        tail.push_back(flow.go(t, st)); noFall();
    } else if (mnem == "mvn" || mnem == "mvp") {
        int dst = o[0], src = o[1];
        g.F(dst); g.F(src);
        std::string dirn = mnem == "mvn" ? "+ 1" : "- 1";
        g.s("r.DB = " + h(dst) + ";");
        g.s("v = RD(" + h((long)src << 16) + " | r.X);");
        g.s("WR(" + h((long)dst << 16) + " | r.Y, v);");
        g.IO();
        g.s("r.X = " + idx("r.X " + dirn) + "; r.Y = " + idx("r.Y " + dirn) + ";");
        g.IO();
        g.flush();
        g.lines.push_back("if (r.A-- != 0) " + flow.go(pc, st));
    } else if (mnem == "brk" || mnem == "cop") {
        g.F(o[0]);
        if (!E) push("r.PB");
        int ret = (pc + 2) & 0xFFFF;
        push(h(ret >> 8)); push(h(ret & 0xFF));
        push(E ? "r.P | 0x10" : "r.P");
        g.s("r.P = (r.P | s2c::FI) & ~s2c::FD; r.PB = 0;");
        int vec = mnem == "brk" ? (E ? 0xFFFE : 0xFFE6) : (E ? 0xFFF4 : 0xFFE4);
        g.s("t = RD(" + h(vec) + ");");
        g.s("t |= RD(" + h(vec + 1) + ") << 8; r.PC = (uint16_t)t;");
        tail.push_back(flow.leave()); noFall();
    } else if (mnem == "nop" || mnem == "wdm")
        g.IO();
    else if (mnem == "wai" || mnem == "stp") {
        g.IO(3);
        g.s(std::string("e.") + (mnem == "wai" ? "setWait" : "setStop") + "(); r.PC = " + h(nxt) + ";");
        tail.push_back(flow.leave()); noFall();
    } else
        throw ConvertError(fmt("unhandled opcode %02X %s", op, mnem.c_str()));
    g.flush();
    fallOut = fall;
    std::vector<std::string> out = g.lines;
    out.insert(out.end(), tail.begin(), tail.end());
    return out;
}

std::string disasm(const Insn& ins)
{
    const std::string& mnem = ops()[ins.op].mnem;
    Mode mode = ops()[ins.op].mode;
    const std::vector<int>& o = ins.operands;
    int pc = ins.addr & 0xFFFF;
    int n = length(ins.op, ins.state);
    if (mode == IMP) return mnem;
    if (mode == ACC) return mnem + " a";
    if (mode == IMM_M || mode == IMM_X) return n == 2 ? mnem + fmt(" #$%02X", o[0]) : mnem + fmt(" #$%04X", o[0] | o[1] << 8);
    if (mode == IMM8) return mnem + fmt(" #$%02X", o[0]);
    if (mode == WDM) return fmt("wdm $%02X", o[0]);
    int w = o.size() >= 2 ? (o[0] | (o[1] << 8)) : 0;
    int l = o.size() >= 3 ? (w | (o[2] << 16)) : 0;
    if (mode == REL) {
        int rel = o[0] & 0x80 ? o[0] - 256 : o[0];
        return mnem + fmt(" $%04X", (pc + 2 + rel) & 0xFFFF);
    }
    if (mode == RELL) return mnem + fmt(" $%04X", (pc + 3 + w) & 0xFFFF);
    std::string f;
    switch (mode) {
    case DP: f = fmt("$%02X", o[0]); break;
    case DPX: f = fmt("$%02X,x", o[0]); break;
    case DPY: f = fmt("$%02X,y", o[0]); break;
    case IND: f = fmt("($%02X)", o[0]); break;
    case INDX: f = fmt("($%02X,x)", o[0]); break;
    case INDY: f = fmt("($%02X),y", o[0]); break;
    case INDL: f = fmt("[$%02X]", o[0]); break;
    case INDLY: f = fmt("[$%02X],y", o[0]); break;
    case ABS: f = fmt("$%04X", w); break;
    case ABSX: f = fmt("$%04X,x", w); break;
    case ABSY: f = fmt("$%04X,y", w); break;
    case LONG: f = fmt("$%06X", l); break;
    case LONGX: f = fmt("$%06X,x", l); break;
    case SR: f = fmt("$%02X,s", o[0]); break;
    case SRIY: f = fmt("($%02X,s),y", o[0]); break;
    case ABSIND: f = fmt("($%04X)", w); break;
    case ABSINDX: f = fmt("($%04X,x)", w); break;
    case ABSINDL: f = fmt("[$%04X]", w); break;
    case PEA: f = fmt("$%04X", w); break;
    case PEI: f = fmt("($%02X)", o[0]); break;
    case BLK: f = fmt("$%02X,$%02X", o[1], o[0]); break;
    case PER: f = fmt("$%04X", (w + pc + 3) & 0xFFFF); break;
    default: break;
    }
    return mnem + " " + f;
}

std::string padRight(std::string s, size_t n) { if (s.size() < n) s.append(n - s.size(), ' '); return s; }

// ---------------------------------------------------------------- writing the C++
const size_t MAX_PART = 1200;

std::string fnName(uint32_t bank, int part) { return fmt("snesBank%02X_%d", bank, part); }
std::string sa1FnName(uint32_t bank, int part) { return fmt("sa1Bank%02X_%d", bank, part); }

std::vector<std::string> functionLines(const std::string& name, uint32_t bank, std::vector<const Insn*> insns,
                                       bool sa1 = false, bool moves = false)
{
    Flow flow;
    flow.bank = bank;
    flow.moves = moves;
    for (const Insn* i : insns) flow.here.insert({ i->addr & 0xFFFF, i->state });
    std::vector<const Insn*> byAddr = insns, order = insns;
    std::sort(byAddr.begin(), byAddr.end(), [](const Insn* a, const Insn* b) {
        return a->addr != b->addr ? a->addr < b->addr : a->state < b->state; });
    std::sort(order.begin(), order.end(), [](const Insn* a, const Insn* b) {
        return a->state != b->state ? a->state < b->state : a->addr < b->addr; });
    std::vector<std::string> out = sa1
        ? std::vector<std::string>{ "bool " + name + "(SNESSA1& bus, uint32_t key)", "{",
                                    "    SNESSA1& e = bus;", "    CPU65816Regs& r = bus.codeRegs();" }
        : std::vector<std::string>{ "bool " + name + "(SnesEngine& e, uint32_t key)", "{",
                                    "    CPU65816::Regs& r = e.regs();", "    SNESBus& bus = e.bus;" };
    out.insert(out.end(), {        "    bool ran = false;", "    uint32_t a = 0, p = 0, t = 0;", "    uint16_t v = 0;",
                                     "    (void)a; (void)p; (void)t; (void)v;", "dispatch:", "    switch (key)", "    {" });
    for (const Insn* i : byAddr)
        out.push_back(fmt("    case 0x%x: goto ", ((i->addr & 0xFFFF) << 3) | i->state) + flow.label(i->addr & 0xFFFF, i->state) + ";");
    out.push_back("    default: return ran;");
    out.push_back("    }");
    out.push_back("    SLOW_PATH()");
    std::pair<long, int> prevFall(-2, 0);
    for (const Insn* i : order) {
        uint32_t pc = i->addr & 0xFFFF;
        if (prevFall.first >= 0 && prevFall != std::pair<long, int>(pc, i->state))
            out.push_back("    " + flow.go((uint32_t)prevFall.first, prevFall.second));
        std::string raw = fmt("%02X", i->op);
        for (int b : i->operands) raw += fmt(" %02X", b);
        out.push_back(flow.label(pc, i->state) + fmt(":   // $%02X:%04X  ", bank, pc) + padRight(raw, 11) + " " +
                      padRight(disasm(*i), 16) + " " + kStateNames[i->state]);
        out.push_back(fmt("    CHK(0x%x);", (pc << 3) | i->state));
        std::pair<long, int> fall;
        std::vector<std::string> lines = emitInsn(*i, flow, fall);
        std::string body = "    { ";
        for (size_t k = 0; k < lines.size(); k++) body += (k ? " " : "") + lines[k];
        out.push_back(body + " }");
        prevFall = fall;
    }
    if (prevFall.first >= 0) out.push_back("    " + flow.go((uint32_t)prevFall.first, prevFall.second));
    out.push_back("}");
    out.push_back("");
    return out;
}

std::string join(const std::vector<std::string>& lines)
{
    std::string s;
    for (const std::string& l : lines) s += l + "\n";
    return s;
}

void writeText(const std::string& path, const std::string& text)
{
    std::ofstream f(fs::u8path(path), std::ios::binary);
    f << text;
    if (!f) throw ConvertError("can't write " + path);
}

struct Part { uint32_t bank; int part; uint32_t lo, hi; std::vector<const Insn*> insns; };

std::vector<Part> splitBank(uint32_t bank, const std::vector<const Insn*>& insns)
{
    std::map<uint32_t, std::vector<const Insn*>> byPc;
    for (const Insn* i : insns) byPc[i->addr & 0xFFFF].push_back(i);
    std::vector<Part> parts;
    std::vector<const Insn*> cur;
    long first = -1;
    for (auto& kv : byPc) {
        if (!cur.empty() && cur.size() + kv.second.size() > MAX_PART) {
            parts.push_back({ bank, (int)parts.size(), (uint32_t)first, kv.first - 1, cur });
            cur.clear();
            first = -1;
        }
        if (first < 0) first = kv.first;
        cur.insert(cur.end(), kv.second.begin(), kv.second.end());
    }
    if (!cur.empty()) parts.push_back({ bank, (int)parts.size(), (uint32_t)first, 0xFFFF, cur });
    return parts;
}

// ---------------------------------------------------------------- ramcode65816.py
bool isRam(uint32_t bank, uint32_t a) { return bank == 0x7E || bank == 0x7F || ((bank & 0x7F) < 0x40 && a < 0x2000); }
uint32_t ramIndex(uint32_t bank, uint32_t a) { return (bank == 0x7E || bank == 0x7F) ? (((bank & 1) << 16) | a) : a; }

enum { W_NEXT, W_REP, W_SEP, W_BRANCH, W_BRA, W_BRL, W_JMP, W_JSR, W_CALL, W_STOP };
int walkKind(int op)
{
    const std::string& m = ops()[op].mnem;
    Mode md = ops()[op].mode;
    if (m == "rep") return W_REP;
    if (m == "sep") return W_SEP;
    if (md == REL) return m == "bra" ? W_BRA : W_BRANCH;
    if (m == "brl") return W_BRL;
    if (m == "jmp" && md == ABS) return W_JMP;
    if (m == "jsr" && md == ABS) return W_JSR;
    if (m == "jsl" || (m == "jsr" && md == ABSINDX)) return W_CALL;
    if (m == "rts" || m == "rtl" || m == "rti" || m == "brk" || m == "cop" || m == "stp" || m == "plp" || m == "xce" ||
        md == ABSIND || md == ABSINDX || md == ABSINDL || m == "jml")
        return W_STOP;
    return W_NEXT;
}

struct Walked { int pc, st, op; std::vector<int> ops; };

// mem: index -> byte, or -1
bool ramWalk(uint32_t entry, int state, const std::map<uint32_t, int>& mem, std::vector<Walked>& insns, std::set<uint32_t>& foot)
{
    const size_t MAX = 4096;
    uint32_t bank = entry >> 16;
    insns.clear();
    foot.clear();
    if (!isRam(bank, entry & 0xFFFF)) return false;
    auto at = [&](uint32_t i) { auto it = mem.find(i); return it == mem.end() ? -1 : it->second; };
    std::vector<std::pair<uint32_t, int>> work{ { entry & 0xFFFF, state } };
    std::set<std::pair<uint32_t, int>> seen;
    while (!work.empty() && insns.size() < MAX) {
        uint32_t pc = work.back().first;
        int st = work.back().second;
        work.pop_back();
        while (insns.size() < MAX) {
            if (seen.count({ pc, st }) || !isRam(bank, pc)) break;
            int op = at(ramIndex(bank, pc));
            if (op < 0) break;
            int n = length(op, st);
            if (pc + n > 0x10000 || !isRam(bank, pc + n - 1)) break;
            std::vector<int> o;
            bool missing = false;
            for (int i = 1; i < n; i++) {
                int b = at(ramIndex(bank, pc + i));
                if (b < 0) missing = true;
                o.push_back(b);
            }
            if (missing) break;
            seen.insert({ pc, st });
            insns.push_back({ (int)pc, st, op, o });
            for (int i = 0; i < n; i++) foot.insert(ramIndex(bank, pc + i));
            int k = walkKind(op);
            uint32_t nxt = pc + n;
            if ((op == 0x5C || op == 0x22) && (uint32_t)o[2] == bank) k = op == 0x5C ? W_JMP : W_JSR;   // (to this bank)
            if (k == W_REP || k == W_SEP) { st = stateAfterRepSep(st, k == W_SEP, o[0]); pc = nxt; }
            else if (k == W_BRANCH) { work.push_back({ (nxt + (o[0] & 0x80 ? o[0] - 256 : o[0])) & 0xFFFF, st }); pc = nxt; }
            else if (k == W_BRA) pc = (nxt + (o[0] & 0x80 ? o[0] - 256 : o[0])) & 0xFFFF;
            else if (k == W_BRL) pc = (nxt + (o[0] | o[1] << 8)) & 0xFFFF;
            else if (k == W_JMP) pc = o[0] | o[1] << 8;
            else if (k == W_JSR) { work.push_back({ (uint32_t)(o[0] | o[1] << 8), st }); pc = nxt; }
            else if (k == W_STOP) break;
            else pc = nxt;
        }
    }
    return !insns.empty() && (uint32_t)insns[0].pc == (entry & 0xFFFF) && insns[0].st == state;
}

uint64_t ramHash(uint32_t entry, int state, const std::vector<std::pair<uint32_t, uint32_t>>& runs,
                 const std::map<uint32_t, int>& mem)
{
    uint64_t hsh = 0xcbf29ce484222325ull;
    auto b = [&](uint8_t v) { hsh = (hsh ^ v) * 0x100000001b3ull; };
    b(entry & 0xFF); b((entry >> 8) & 0xFF); b(entry >> 16); b((uint8_t)state);
    for (auto& r : runs) {
        b(r.first & 0xFF); b((r.first >> 8) & 0xFF); b(r.first >> 16); b(r.second & 0xFF); b(r.second >> 8);
        for (uint32_t i = 0; i < r.second; i++) b((uint8_t)mem.at(r.first + i));
    }
    return hsh;
}

std::vector<std::string> split(const std::string& s)
{
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string w;
    while (in >> w) out.push_back(w);
    return out;
}

bool parseHex(const std::string& s, uint64_t& v)
{
    if (s.empty() || s.size() > 16) return false;
    v = 0;
    for (char c : s) {
        int d = isdigit((unsigned char)c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | d;
    }
    return true;
}

bool readRamLine(const std::string& line, Analysis& ana)
{
    std::vector<std::string> parts = split(line);
    if (parts.size() < 4) return false;
    uint64_t entry, hsh;
    int state = parseState(parts[2]);
    if (!parseHex(parts[1], entry) || state < 0 || !parseHex(parts[3], hsh)) return false;
    std::map<uint32_t, int> mem;
    std::vector<std::pair<uint32_t, uint32_t>> runs;
    for (size_t k = 4; k < parts.size(); k++) {
        size_t colon = parts[k].find(':');
        uint64_t at;
        if (colon == std::string::npos || !parseHex(parts[k].substr(0, colon), at)) return false;
        std::string hex = parts[k].substr(colon + 1);
        if (hex.size() % 2) return false;
        uint32_t start = (uint32_t)(at - 0x7E0000);
        for (size_t i = 0; i < hex.size(); i += 2) {
            uint64_t b;
            if (!parseHex(hex.substr(i, 2), b)) return false;
            mem[start + (uint32_t)(i / 2)] = (int)b;
        }
        runs.push_back({ start, (uint32_t)(hex.size() / 2) });
    }
    auto key = std::make_tuple((uint32_t)entry, state, hsh);
    if (ana.ramKeys.count(key)) return true;
    std::vector<Walked> walked;
    std::set<uint32_t> foot;
    std::vector<std::pair<uint32_t, uint32_t>> fr;
    bool ok = ramWalk((uint32_t)entry, state, mem, walked, foot);
    if (ok) {
        for (uint32_t i : foot) {
            if (!fr.empty() && fr.back().first + fr.back().second == i) fr.back().second++;
            else fr.push_back({ i, 1 });
        }
        ok = fr == runs && ramHash((uint32_t)entry, state, runs, mem) == hsh;
    }
    if (!ok) {
        ana.notes.push_back(fmt("code in RAM at $%06X (%s, hash %016llX): its bytes don't give its footprint and hash; left out",
                                (unsigned)entry, kStateNames[state], (unsigned long long)hsh));
        return false;
    }
    Analysis::RamCode rc;
    rc.entry = (uint32_t)entry; rc.state = state; rc.hash = hsh; rc.runs = runs;
    uint32_t bank = (uint32_t)entry & 0xFF0000;
    for (const Walked& w : walked) {
        std::unique_ptr<Insn> i(new Insn);
        i->addr = bank | w.pc; i->op = w.op; i->operands = w.ops; i->state = w.st; i->len = length(w.op, w.st); i->ram = true;
        rc.insns.push_back(std::move(i));
    }
    ana.ramKeys.insert(key);
    ana.ram.push_back(std::move(rc));
    return true;
}

// (sa1: where "A" lines go, the SA-1's code; null: they're left out)
long readTrace(const std::string& path, const Rom& rom, Analysis& ana, Analysis* sa1, std::ostream& log)
{
    std::ifstream f(fs::u8path(path));
    if (!f) return 0;
    long n = 0;
    std::string line;
    while (std::getline(f, line)) {
        size_t a = line.find_first_not_of(" \t\r\n"), b = line.find_last_not_of(" \t\r\n");
        line = a == std::string::npos ? std::string() : line.substr(a, b - a + 1);
        if (line.rfind("# rom sha256 ", 0) == 0) {
            std::vector<std::string> w = split(line);
            std::string sha = w.back();
            for (char& c : sha) c = (char)tolower((unsigned char)c);
            if (sha != rom.sha256) {
                log << path << ": made with another ROM, not used\n";
                return 0;
            }
            continue;
        }
        if (line.empty() || line[0] == '#' || line.rfind("D ", 0) == 0) continue;   // (D: ROM data, for standalone builds)
        if (line.rfind("R ", 0) == 0) {
            if (readRamLine(line, ana)) n++;
            continue;
        }
        if (line.rfind("A ", 0) == 0) {
            std::vector<std::string> w = split(line);
            uint64_t addr;
            if (w.size() < 3 || !parseHex(w[1], addr) || parseState(w[2]) < 0) continue;
            if (sa1) {
                sa1->seed((uint32_t)addr, parseState(w[2]));
                n++;
            }
            continue;
        }
        std::vector<std::string> w = split(line);
        uint64_t addr;
        if (w.size() < 2 || !parseHex(w[0], addr) || parseState(w[1]) < 0) continue;
        ana.seed((uint32_t)addr, parseState(w[1]));
        n++;
    }
    return n;
}

}  // namespace

bool isSnesRomName(const std::string& path)
{
    std::string p = path;
    for (char& c : p) c = (char)tolower((unsigned char)c);
    return p.size() > 4 && (p.compare(p.size() - 4, 4, ".sfc") == 0 || p.compare(p.size() - 4, 4, ".smc") == 0);
}

bool readSnesRom(const std::string& path, std::vector<uint8_t>& data) { return loadRom(path, data); }

SnesRomInfo readSnesRomInfo(const std::string& path)
{
    SnesRomInfo info;
    Rom rom;
    if (!loadRom(path, rom.data)) { info.error = "can't read the file"; return info; }
    if (rom.data.size() < 0x8000) { info.error = "too small for a SNES ROM"; return info; }
    rom.detect();
    info.ok = true;
    info.title = rom.title;
    info.mapping = kMappingNames[rom.mapping];
    info.fast = rom.fast;
    info.romKB = (int)(rom.data.size() / 1024);
    int ramSize = rom.data[rom.header + 0x18];
    info.sramKB = ramSize > 0 && ramSize <= 7 ? (1 << ramSize) : 0;
    info.chipset = rom.chipset;
    info.chip = rom.chip;
    info.supported = snesChipSupported(rom.chip);
    return info;
}

SnesConvertResult convertSnesRom(const SnesConvertOptions& o, std::ostream& log)
{
    Rom rom;
    if (!loadRom(o.rom, rom.data)) throw ConvertError("can't read " + o.rom);
    if (rom.data.size() < 0x8000) throw ConvertError(o.rom + ": too small for a SNES ROM");
    rom.sha256 = nes2cpp_sha256::sha256Hex(rom.data.data(), rom.data.size());
    rom.detect();
    if (!snesChipSupported(rom.chip))
        throw ConvertError(fmt("\"%s\" has %s: snes2cpp handles ROM-only cartridges (with or without SRAM) "
                               "and the enhancement chips but the ST018, the Super Game Boy and the Satellaview",
                               rom.title.c_str(), rom.chip.c_str()));
    std::vector<std::string> optLines;
    if (o.opt != "build")
        optLines = { "#if defined(__GNUC__) && !defined(__clang__)", "#pragma GCC optimize(\"O" + o.opt + "\")", "#endif" };
    log << "\"" << rom.title << "\": " << kMappingNames[rom.mapping] << (rom.fast ? " FastROM" : "") << ", "
        << rom.data.size() / 1024 << " KB" << (rom.chip.empty() ? "" : ", " + rom.chip) << "\n";

    Analysis ana(rom);
    ana.seed(rom.vector(0xFFFC), E_STATE);
    for (int v : { 0xFFEA, 0xFFEE }) {
        int t = rom.vector(v);
        if (t >= 0x8000 || rom.mapping != LOROM)
            for (int s = 0; s < 4; s++) ana.seed(t, s);
    }
    // (the SA-1's code: only what the code records have, for an SA-1 cartridge)
    Analysis sa1(rom);
    long traced = 0;
    for (const std::string& t : o.traces) {
        std::error_code ec;
        if (fs::exists(fs::u8path(t), ec)) traced += readTrace(t, rom, ana, rom.chip == "SA-1" ? &sa1 : nullptr, log);
    }
    ana.solve();
    sa1.solve();

    // ---- write_all
    std::error_code ec;
    fs::create_directories(fs::u8path(o.outDir), ec);
    for (auto& e : fs::directory_iterator(fs::u8path(o.outDir), ec)) {
        std::string name = e.path().filename().u8string();
        if ((name.rfind("SnesBank", 0) == 0 || name.rfind("SnesRam", 0) == 0 || name.rfind("SnesSA1Bank", 0) == 0) &&
            name.size() > 4 &&
            name.compare(name.size() - 4, 4, ".cpp") == 0)
            fs::remove(e.path(), ec);
    }
    std::map<uint32_t, std::vector<const Insn*>> byBank;
    for (auto& kv : ana.insns) byBank[kv.second->addr >> 16].push_back(kv.second.get());
    std::vector<Part> parts;
    for (auto& kv : byBank)
        for (Part& p : splitBank(kv.first, kv.second)) {
            std::vector<std::string> head = {
                fmt("// Generated by snes/converter/snes2cpp.py from \"%s\": bank $%02X, $%04X-$%04X, %zu instructions",
                    rom.title.c_str(), p.bank, p.lo, p.hi, p.insns.size()),
                "// (states: mx/mX/Mx/MX = native mode, capital = that flag set (8 bits); E = emulation mode)", "" };
            head.insert(head.end(), optLines.begin(), optLines.end());
            head.push_back("#include \"SnesGen.hpp\"");
            head.push_back("");
            std::vector<std::string> fn = functionLines(fnName(p.bank, p.part), p.bank, p.insns, false, rom.sdd1);
            head.insert(head.end(), fn.begin(), fn.end());
            writeText((fs::u8path(o.outDir) / fmt("SnesBank%02X_%d.cpp", p.bank, p.part)).u8string(), join(head));
            parts.push_back(p);
        }
    long ramInsns = 0;
    for (auto& r : ana.ram) ramInsns += (long)r.insns.size();
    std::vector<std::string> out = {
        fmt("// Generated by snes/converter/snes2cpp.py from \"%s\" (%s): %zu instructions in %zu function(s)",
            rom.title.c_str(), kMappingNames[rom.mapping], ana.insns.size(), parts.size()),
        "", "#include \"SnesEngine.hpp\"", "" };
    for (const Part& p : parts) out.push_back("bool " + fnName(p.bank, p.part) + "(SnesEngine& e, uint32_t key);");
    out.push_back("");
    out.push_back("namespace");
    out.push_back("{");
    for (auto& kv : byBank) {
        uint32_t bank = kv.first;
        std::vector<const Part*> mine;
        for (const Part& p : parts)
            if (p.bank == bank) mine.push_back(&p);
        out.push_back(fmt("bool bank%02X(SnesEngine& e, uint32_t key)", bank));
        out.push_back("{");
        out.push_back("    uint32_t pc = key >> 3;");
        out.push_back("    (void)pc;");
        for (size_t k = 0; k + 1 < mine.size(); k++)
            out.push_back(fmt("    if (pc <= 0x%04x) return ", mine[k]->hi) + fnName(bank, mine[k]->part) + "(e, key);");
        out.push_back("    return " + fnName(bank, mine.back()->part) + "(e, key);");
        out.push_back("}");
    }
    out.push_back("}");
    out.push_back("");
    std::vector<std::string> table(256, "nullptr");
    for (auto& kv : byBank) table[kv.first] = fmt("bank%02X", kv.first);
    out.push_back("extern const SnesEngine::BankFn kSnesBanks[256] = {");
    for (int i = 0; i < 256; i += 8) {
        std::string l = "    ";
        for (int k = 0; k < 8; k++) l += (k ? ", " : "") + table[i + k];
        out.push_back(l + ",");
    }
    out.push_back("};");
    out.push_back(fmt("extern const unsigned long kSnesTranslated = %ldUL;",
                      (long)ana.insns.size() + ramInsns + (long)sa1.insns.size()));

    // ---- write_ram
    {
        std::vector<std::string> names;
        std::vector<std::vector<size_t>> files;
        std::vector<size_t> cur;
        size_t size = 0;
        for (size_t n = 0; n < ana.ram.size(); n++) {
            names.push_back(fmt("snesRam%zu", n));
            if (!cur.empty() && size + ana.ram[n].insns.size() > MAX_PART) {
                files.push_back(cur);
                cur.clear();
                size = 0;
            }
            cur.push_back(n);
            size += ana.ram[n].insns.size();
        }
        if (!cur.empty()) files.push_back(cur);
        for (size_t k = 0; k < files.size(); k++) {
            std::vector<std::string> lines = {
                "// Generated by snes/converter/snes2cpp.py from \"" + rom.title + "\": code the game runs in work RAM",
                "// (states: mx/mX/Mx/MX = native mode, capital = that flag set (8 bits); E = emulation mode)", "" };
            lines.insert(lines.end(), optLines.begin(), optLines.end());
            lines.push_back("#include \"SnesGen.hpp\"");
            lines.push_back("");
            for (size_t n : files[k]) {
                const Analysis::RamCode& rc = ana.ram[n];
                lines.push_back(fmt("// entry $%06X %s, hash %016llX", rc.entry, kStateNames[rc.state], (unsigned long long)rc.hash));
                std::vector<const Insn*> v;
                for (auto& i : rc.insns) v.push_back(i.get());
                std::vector<std::string> fn = functionLines(names[n], rc.entry >> 16, v, false);
                lines.insert(lines.end(), fn.begin(), fn.end());
            }
            writeText((fs::u8path(o.outDir) / fmt("SnesRam%zu.cpp", k)).u8string(), join(lines));
        }
        out.push_back("");
        for (const std::string& n : names) out.push_back("bool " + n + "(SnesEngine& e, uint32_t key);");
        std::vector<std::pair<uint32_t, uint32_t>> runs;
        std::vector<std::string> entries;
        std::vector<std::pair<uint32_t, size_t>> insns;
        for (size_t n = 0; n < ana.ram.size(); n++) {
            const Analysis::RamCode& rc = ana.ram[n];
            entries.push_back(fmt("    { 0x%06x, %d, 0x%016llxull, %zu, %zu, ", rc.entry, rc.state, (unsigned long long)rc.hash,
                                  runs.size(), rc.runs.size()) + names[n] + " },");
            runs.insert(runs.end(), rc.runs.begin(), rc.runs.end());
            for (auto& i : rc.insns) insns.push_back({ (i->addr >> 16) << 19 | (i->addr & 0xFFFF) << 3 | (uint32_t)i->state, n });
        }
        std::sort(insns.begin(), insns.end());
        out.push_back("namespace");
        out.push_back("{");
        out.push_back("const SnesEngine::RamEntry kRamEntries[] = {");
        if (entries.empty()) out.push_back("    { 0, 0, 0, 0, 0, nullptr },");
        out.insert(out.end(), entries.begin(), entries.end());
        out.push_back("};");
        out.push_back("const SnesEngine::RamRun kRamRuns[] = {");
        if (runs.empty()) out.push_back("    { 0, 0 },");
        for (auto& r : runs) out.push_back(fmt("    { 0x%05x, %u },", r.first, r.second));
        out.push_back("};");
        out.push_back("const SnesEngine::RamInsn kRamInsns[] = {");
        if (insns.empty()) out.push_back("    { 0, 0 },");
        for (auto& i : insns) out.push_back(fmt("    { 0x%07x, %zu },", i.first, i.second));
        out.push_back("};");
        out.push_back("}");
        out.push_back(fmt("extern const SnesEngine::RamNative kSnesRam = { kRamEntries, %zu, kRamRuns, kRamInsns, %zu };",
                          entries.size(), insns.size()));
    }

    // ---- write_sa1: the SA-1's code, and kSnesSa1Banks (all null for other cartridges)
    std::map<uint32_t, std::vector<const Insn*>> sa1ByBank;
    for (auto& kv : sa1.insns) sa1ByBank[kv.second->addr >> 16].push_back(kv.second.get());
    std::vector<Part> sa1Parts;
    for (auto& kv : sa1ByBank)
        for (Part& p : splitBank(kv.first, kv.second)) {
            std::vector<std::string> head = {
                fmt("// Generated by snes/converter/snes2cpp.py from \"%s\": the SA-1's code in bank $%02X, $%04X-$%04X, "
                    "%zu instructions", rom.title.c_str(), p.bank, p.lo, p.hi, p.insns.size()),
                "// (states: mx/mX/Mx/MX = native mode, capital = that flag set (8 bits); E = emulation mode)", "" };
            head.insert(head.end(), optLines.begin(), optLines.end());
            head.push_back("#define SNES2CPP_SA1_CODE");
            head.push_back("#include \"SnesGen.hpp\"");
            head.push_back("");
            std::vector<std::string> fn = functionLines(sa1FnName(p.bank, p.part), p.bank, p.insns, true);
            head.insert(head.end(), fn.begin(), fn.end());
            writeText((fs::u8path(o.outDir) / fmt("SnesSA1Bank%02X_%d.cpp", p.bank, p.part)).u8string(), join(head));
            sa1Parts.push_back(p);
        }
    out.push_back("");
    for (const Part& p : sa1Parts) out.push_back("bool " + sa1FnName(p.bank, p.part) + "(SNESSA1& e, uint32_t key);");
    out.push_back("namespace");
    out.push_back("{");
    for (auto& kv : sa1ByBank) {
        uint32_t bank = kv.first;
        std::vector<const Part*> mine;
        for (const Part& p : sa1Parts)
            if (p.bank == bank) mine.push_back(&p);
        out.push_back(fmt("bool sa1Bank%02X(SNESSA1& e, uint32_t key)", bank));
        out.push_back("{");
        out.push_back("    uint32_t pc = key >> 3;");
        out.push_back("    (void)pc;");
        for (size_t k = 0; k + 1 < mine.size(); k++)
            out.push_back(fmt("    if (pc <= 0x%04x) return ", mine[k]->hi) + sa1FnName(bank, mine[k]->part) + "(e, key);");
        out.push_back("    return " + sa1FnName(bank, mine.back()->part) + "(e, key);");
        out.push_back("}");
    }
    out.push_back("}");
    std::vector<std::string> sa1Table(256, "nullptr");
    for (auto& kv : sa1ByBank) sa1Table[kv.first] = fmt("sa1Bank%02X", kv.first);
    out.push_back("extern const SNESSA1::CodeFn kSnesSa1Banks[256] = {");
    for (int i = 0; i < 256; i += 8) {
        std::string l = "    ";
        for (int k = 0; k < 8; k++) l += (k ? ", " : "") + sa1Table[i + k];
        out.push_back(l + ",");
    }
    out.push_back("};");
    writeText((fs::u8path(o.outDir) / "SnesGame.cpp").u8string(), join(out));

    // ---- the report
    int perState[5] = {};
    for (auto& kv : ana.insns) perState[kv.second->state]++;
    std::set<uint32_t> banks;
    for (const Part& p : parts) banks.insert(p.bank);
    log << "wrote " << ana.insns.size() << " instructions in " << parts.size() << " function(s), banks";
    for (uint32_t b : banks) log << fmt(" $%02X", b);
    log << "\n  by state: ";
    bool firstState = true;
    for (int s = 0; s < 5; s++)
        if (perState[s]) { log << (firstState ? "" : ", ") << kStateNames[s] << " " << perState[s]; firstState = false; }
    log << "\n  " << ana.tables << " jump table(s) and " << ana.inlineTables
        << " table(s) after jump-engine calls guessed, " << ana.callSites.size() << " call(s)\n";
    if (!ana.ram.empty()) log << "  " << ana.ram.size() << " piece(s) of code in RAM, " << ramInsns << " instructions\n";
    if (rom.chip == "SA-1") {
        if (!sa1.insns.empty()) {
            log << "  the SA-1's code: " << sa1.insns.size() << " instructions in " << sa1Parts.size() << " function(s), banks";
            for (auto& kv : sa1ByBank) log << fmt(" $%02X", kv.first);
            log << "\n";
        } else
            log << "  the SA-1's code: none in the code records yet (it runs on the interpreter and is logged)\n";
    }
    for (const std::string& n : ana.notes) log << "  " << n << "\n";
    for (const std::string& n : sa1.notes) log << "  " << n << "\n";
    if (traced) log << "  " << traced << " entry point(s) from code records\n";
    else
        log << "\nNo code record yet: only code reachable from the vectors was found. Play the game: what it runs "
               "interpreted is logged to ~/.config/nes2cpp/<program>.trace and the next build translates it.\n";

    SnesConvertResult r;
    r.title = rom.title;
    r.mapping = kMappingNames[rom.mapping];
    r.instructions = (long)ana.insns.size() + ramInsns + (long)sa1.insns.size();
    r.functions = (int)(parts.size() + sa1Parts.size());
    r.ramPieces = (int)ana.ram.size();
    r.traced = traced;
    return r;
}

}  // namespace nes2cpp
