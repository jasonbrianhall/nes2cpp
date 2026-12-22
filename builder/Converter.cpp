// C++ port of converter/banked.py. It writes the same files: keep the two in
// step (tools/check_converter.sh compares them on a ROM). Comments here are
// short; banked.py explains each heuristic.
#include "Converter.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

#include "Util.hpp"

namespace nes2cpp
{
namespace
{

const char* const TAB = "    ";
const int RTI_RESULT = -1;
const int BRK_RESULT = -2;

enum Mode { IMP, ACC, IMM, ZP, ZPX, ZPY, REL, ABS, ABX, ABY, IND, IZX, IZY };
const int kOperandSize[] = {0, 0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 1, 1};
const char* const kModeNames[] = {"imp", "acc", "imm", "zp", "zpx", "zpy", "rel",
                                  "abs", "abx", "aby", "ind", "izx", "izy"};

// Official 6502 opcodes, as in converter/opcodes6502.py
const char* const kOpcodeTable =
    "00 brk imp 7|01 ora izx 6|05 ora zp 3|06 asl zp 5|08 php imp 3|09 ora imm 2|0a asl acc 2|"
    "0d ora abs 4|0e asl abs 6|10 bpl rel 2|11 ora izy 5|15 ora zpx 4|16 asl zpx 6|18 clc imp 2|"
    "19 ora aby 4|1d ora abx 4|1e asl abx 7|20 jsr abs 6|21 and izx 6|24 bit zp 3|25 and zp 3|"
    "26 rol zp 5|28 plp imp 4|29 and imm 2|2a rol acc 2|2c bit abs 4|2d and abs 4|2e rol abs 6|"
    "30 bmi rel 2|31 and izy 5|35 and zpx 4|36 rol zpx 6|38 sec imp 2|39 and aby 4|3d and abx 4|"
    "3e rol abx 7|40 rti imp 6|41 eor izx 6|45 eor zp 3|46 lsr zp 5|48 pha imp 3|49 eor imm 2|"
    "4a lsr acc 2|4c jmp abs 3|4d eor abs 4|4e lsr abs 6|50 bvc rel 2|51 eor izy 5|55 eor zpx 4|"
    "56 lsr zpx 6|58 cli imp 2|59 eor aby 4|5d eor abx 4|5e lsr abx 7|60 rts imp 6|61 adc izx 6|"
    "65 adc zp 3|66 ror zp 5|68 pla imp 4|69 adc imm 2|6a ror acc 2|6c jmp ind 5|6d adc abs 4|"
    "6e ror abs 6|70 bvs rel 2|71 adc izy 5|75 adc zpx 4|76 ror zpx 6|78 sei imp 2|79 adc aby 4|"
    "7d adc abx 4|7e ror abx 7|81 sta izx 6|84 sty zp 3|85 sta zp 3|86 stx zp 3|88 dey imp 2|"
    "8a txa imp 2|8c sty abs 4|8d sta abs 4|8e stx abs 4|90 bcc rel 2|91 sta izy 6|94 sty zpx 4|"
    "95 sta zpx 4|96 stx zpy 4|98 tya imp 2|99 sta aby 5|9a txs imp 2|9d sta abx 5|a0 ldy imm 2|"
    "a1 lda izx 6|a2 ldx imm 2|a4 ldy zp 3|a5 lda zp 3|a6 ldx zp 3|a8 tay imp 2|a9 lda imm 2|"
    "aa tax imp 2|ac ldy abs 4|ad lda abs 4|ae ldx abs 4|b0 bcs rel 2|b1 lda izy 5|b4 ldy zpx 4|"
    "b5 lda zpx 4|b6 ldx zpy 4|b8 clv imp 2|b9 lda aby 4|ba tsx imp 2|bc ldy abx 4|bd lda abx 4|"
    "be ldx aby 4|c0 cpy imm 2|c1 cmp izx 6|c4 cpy zp 3|c5 cmp zp 3|c6 dec zp 5|c8 iny imp 2|"
    "c9 cmp imm 2|ca dex imp 2|cc cpy abs 4|cd cmp abs 4|ce dec abs 6|d0 bne rel 2|d1 cmp izy 5|"
    "d5 cmp zpx 4|d6 dec zpx 6|d8 cld imp 2|d9 cmp aby 4|dd cmp abx 4|de dec abx 7|e0 cpx imm 2|"
    "e1 sbc izx 6|e4 cpx zp 3|e5 sbc zp 3|e6 inc zp 5|e8 inx imp 2|e9 sbc imm 2|ea nop imp 2|"
    "ec cpx abs 4|ed sbc abs 4|ee inc abs 6|f0 beq rel 2|f1 sbc izy 5|f5 sbc zpx 4|f6 inc zpx 6|"
    "f8 sed imp 2|f9 sbc aby 4|fd sbc abx 4|fe inc abx 7";

struct OpInfo
{
    bool valid = false;
    std::string name;
    Mode mode = IMP;
    int cycles = 0;
};

const OpInfo* opcodes()
{
    static OpInfo table[256];
    static bool ready = false;
    if (ready) return table;
    std::istringstream all(kOpcodeTable);
    std::string entry;
    while (std::getline(all, entry, '|'))
    {
        std::istringstream f(entry);
        std::string code, name, mode;
        int cycles = 0;
        f >> code >> name >> mode >> cycles;
        OpInfo& op = table[std::strtol(code.c_str(), nullptr, 16) & 0xff];
        op.valid = true;
        op.name = name;
        op.cycles = cycles;
        for (int m = 0; m <= IZY; m++)
            if (mode == kModeNames[m]) op.mode = (Mode)m;
    }
    ready = true;
    return table;
}

bool isOpcode(int byte) { return opcodes()[byte & 0xff].valid; }

bool isBranch(const std::string& n)
{
    return n == "bpl" || n == "bmi" || n == "bvc" || n == "bvs" || n == "bcc" || n == "bcs" ||
           n == "bne" || n == "beq";
}

// Python's %: never negative for a positive modulus
int pymod(int a, int m) { return ((a % m) + m) % m; }

int64_t key(int chunk, int addr) { return ((int64_t)chunk << 24) | (int64_t)(addr & 0xffffff); }

const int NONE = -1000000;   // "None" for a chunk

// Boards the runtime has in runtime/Mappers.cpp (from WarpNES). Their code is
// cut into 8 KB chunks, like MMC3's, whatever size the board's banks are, and
// a jump out of the 8 KB window it's in goes through the dispatcher.
static const int extMappers[] = {
    11, 13, 16, 18, 19, 21, 22, 23, 24, 25, 26, 28, 30, 32, 33, 34, 40, 48, 64, 65,
    66, 67, 68, 69, 70, 71, 72, 73, 75, 76, 78, 79, 80, 82, 85, 86, 87, 88, 89, 92,
    93, 94, 95, 97, 113, 140, 152, 154, 158, 159, 180, 184, 185, 206, 207, 210, 228, 232};

bool isExtMapper(int mapper)
{
    return std::find(std::begin(extMappers), std::end(extMappers), mapper) != std::end(extMappers);
}

// The 8 KB bank at $E000 at power-on (where the RESET vector is read) when it
// isn't the last one. Must match Mappers.cpp.
static int extPowerOnBank(int mapper)
{
    switch (mapper)
    {
    case 11: case 34: case 66: case 79: case 86: case 113: case 140: case 228: return 3;
    case 40: case 232: return 7;
    case 92: case 97: case 180: return 1;
    default: return -1;
    }
}

// Registers below $8000 that switch PRG (the rest switch it from $8000-$FFFF)
static bool extLowPrg(int mapper, int& lo, int& hi)
{
    switch (mapper)
    {
    case 79: case 113: lo = 0x4100; hi = 0x5fff; return true;
    case 86: lo = 0x6000; hi = 0x6fff; return true;
    case 140: case 16: case 159: lo = 0x6000; hi = 0x7fff; return true;
    case 34: lo = hi = 0x7ffd; return true;
    case 80: case 82: case 207: lo = 0x7ef0; hi = 0x7eff; return true;
    default: return false;
    }
}

// ------------------------------------------------------------------ ROM
struct Rom
{
    std::vector<uint8_t> prg;
    std::vector<uint8_t> header, chr;   // (standalone builds: no trainer bit; CHR ROM)
    int prgSize = 0, mapper = 0, chunkSize = 0, chunks = 0, fixed = NONE;
    bool uxromLike = false, prgSwitchable = false;
    bool mmc3 = false, ext = false;     // MMC3 and its TxSROM / TQROM boards; a Mappers.cpp board
    // MMC3 PRG mode (bit 6 of the $8000 writes), when the code shows one:
    // 0 = second-to-last bank fixed at $C000, 1 = at $8000. NONE: not known
    mutable int mmc3Mode = NONE;

    explicit Rom(const std::string& path)
    {
        std::vector<uint8_t> data;
        if (!readFile(path, data)) throw ConvertError(path + ": can't read it");
        if (data.size() < 16 || data[0] != 'N' || data[1] != 'E' || data[2] != 'S' || data[3] != 0x1a)
            throw ConvertError(path + ": not an iNES ROM");
        int prgUnits = data[4];
        if ((data[7] & 0x0c) == 0x08) prgUnits |= (data[9] & 0x0f) << 8;   // NES 2.0
        prgSize = prgUnits * 0x4000;
        mapper = (data[6] >> 4) | (data[7] & 0xf0);
        size_t offset = 16 + ((data[6] & 0x04) ? 512 : 0);
        if (prgSize == 0 || data.size() < offset + (size_t)prgSize)
            throw ConvertError(path + ": the file is shorter than its header says");
        prg.assign(data.begin() + offset, data.begin() + offset + prgSize);
        header.assign(data.begin(), data.begin() + 16);
        header[6] &= (uint8_t)~0x04;
        int chrUnits = data[5];
        if ((data[7] & 0x0c) == 0x08) chrUnits |= (data[9] & 0xf0) << 4;
        size_t chrStart = offset + (size_t)prgSize;
        chr.assign((size_t)chrUnits * 0x2000, 0);
        for (size_t k = 0; k < chr.size() && chrStart + k < data.size(); k++) chr[k] = data[chrStart + k];
        if (!converterSupports(mapper)) throw ConvertError(format("mapper %d is not supported", mapper));
        mmc3 = mapper == 4 || mapper == 118 || mapper == 119;
        ext = isExtMapper(mapper);
        uxromLike = mapper == 1 || mapper == 2;
        if (uxromLike) chunkSize = 0x4000;
        else if (mmc3 || ext || mapper == 5 || mapper == 9) chunkSize = 0x2000;
        else chunkSize = std::min(prgSize, 0x8000);
        chunks = std::max(1, prgSize / chunkSize);
        fixed = uxromLike ? chunks - 1 : NONE;
        if (mapper == 9)
        {
            if (prgSize < 0x8000) throw ConvertError("MMC2 ROM with less than 32 KB PRG");
            chunks = prgSize / 0x2000 - 2;
            fixed = chunks - 1;
        }
        prgSwitchable = mapper == 1 || mapper == 2 || mapper == 5 || mapper == 7 || mapper == 9 || mmc3 || ext;
    }

    bool sameWindow(int a, int b) const { return !(mmc3 || ext || mapper == 5) || ((a ^ b) & 0xe000) == 0; }

    int byte(int chunk, int addr) const
    {
        long index;
        if (mapper == 9)
        {
            if (chunk == fixed) index = (long)prgSize - 0x6000 + pymod(addr - 0xa000, 0x6000);
            else index = (long)chunk * 0x2000 + (addr & 0x1fff);
        }
        else
            index = (long)chunk * chunkSize + pymod(addr, chunkSize);
        return index >= 0 && index < (long)prg.size() ? prg[index] : 0;
    }

    long prgOffset(int chunk, int addr) const
    {
        if (mapper == 9)
        {
            if (chunk == fixed) return (long)prgSize - 0x6000 + pymod(addr - 0xa000, 0x6000);
            return (long)chunk * 0x2000 + (addr & 0x1fff);
        }
        return (long)chunk * chunkSize + pymod(addr, chunkSize);
    }

    int chunkAt(long offset) const
    {
        if (mapper == 9) return offset >= prgSize - 0x6000 ? fixed : (int)(offset / 0x2000);
        return std::min((int)(offset / chunkSize), chunks - 1);
    }

    // CPU address of a PRG byte, or -1 when its bank can be in more than one window
    long cpuAddress(long offset) const
    {
        int chunk = chunkAt(offset);
        if (mapper == 9)
        {
            if (chunk == fixed) return 0xa000 + offset - (prgSize - 0x6000);
            return 0x8000 + (offset & 0x1fff);
        }
        if (uxromLike) return (chunk == fixed ? 0xc000 : 0x8000) + (offset & 0x3fff);
        if (mmc3 || ext || mapper == 5) return -1;
        return 0x10000 - chunkSize + offset % chunkSize;
    }

    bool addrOk(int chunk, int addr) const
    {
        if (addr < 0x8000 || addr > 0xffff) return false;
        if (uxromLike) return chunk == fixed ? addr >= 0xc000 : addr < 0xc000;
        if (mapper == 9) return chunk == fixed ? addr >= 0xa000 : addr < 0xa000;
        return true;
    }

    // Chunk a direct jump/call lands in, or NONE when it depends on the bank
    // selected at run time
    int resolve(int srcChunk, int srcAddr, int target) const
    {
        if (target < 0x8000) return NONE;
        if (mmc3)
        {
            // $E000 is fixed in both PRG modes; the second-to-last bank is
            // fixed at $C000 (mode 0) or $8000 (mode 1)
            if (target >= 0xe000) return chunks - 1;
            if (((srcAddr ^ target) & 0xe000) == 0) return srcChunk;
            if (mmc3Mode != NONE && (target & 0xe000) == (mmc3Mode ? 0x8000 : 0xc000)) return chunks - 2;
            return NONE;
        }
        if (mapper == 5 || ext) return sameWindow(srcAddr, target) ? srcChunk : NONE;
        if (uxromLike || mapper == 9)
        {
            int split = mapper == 9 ? 0xa000 : 0xc000;
            if (target >= split) return fixed;
            if (srcAddr < split) return srcChunk;
            return NONE;
        }
        return srcChunk;
    }

    int powerOnChunk() const
    {
        if (ext)
        {
            int bank = extPowerOnBank(mapper);
            return bank < 0 ? chunks - 1 : bank % chunks;
        }
        if (mmc3 || mapper == 5) return chunks - 1;
        return uxromLike || mapper == 9 ? fixed : 0;
    }
};

// ------------------------------------------------------------------ instructions
struct Ins
{
    int chunk = 0, addr = 0, opcode = 0;
    std::string name;
    Mode mode = IMP;
    int cycles = 0, size = 1, lo = 0, hi = 0, operand = 0;

    Ins(const Rom& rom, int c, int a) : chunk(c), addr(a)
    {
        opcode = rom.byte(c, a);
        const OpInfo& op = opcodes()[opcode];
        name = op.name;
        mode = op.mode;
        cycles = op.cycles;
        size = 1 + kOperandSize[mode];
        lo = size > 1 ? rom.byte(c, (a + 1) & 0xffff) : 0;
        hi = size > 2 ? rom.byte(c, (a + 2) & 0xffff) : 0;
        operand = lo | (hi << 8);
    }
    // An instruction of code in RAM (chunk -1): mem[address] is its byte, -1 none (read as 0)
    Ins(const std::vector<int>& mem, int a) : chunk(-1), addr(a)
    {
        auto byteAt = [&](int x) { return mem[x & 0xffff] < 0 ? 0 : mem[x & 0xffff]; };
        opcode = byteAt(a);
        const OpInfo& op = opcodes()[opcode];
        name = op.name;
        mode = op.mode;
        cycles = op.cycles;
        size = 1 + kOperandSize[mode];
        lo = size > 1 ? byteAt(a + 1) : 0;
        hi = size > 2 ? byteAt(a + 2) : 0;
        operand = lo | (hi << 8);
    }
    int next() const { return addr + size; }
    int branchTarget() const { return (addr + 2 + (lo >= 128 ? lo - 256 : lo)) & 0xffff; }

    std::string text() const
    {
        std::string b;
        for (int k = 0; k < size; k++)
        {
            if (k) b += ' ';
            b += format("%02X", k == 0 ? opcode : k == 1 ? lo : hi);
        }
        std::string arg;
        switch (mode)
        {
        case IMP: break;
        case ACC: arg = "a"; break;
        case IMM: arg = format("#$%02X", lo); break;
        case ZP: arg = format("$%02X", lo); break;
        case ZPX: arg = format("$%02X,x", lo); break;
        case ZPY: arg = format("$%02X,y", lo); break;
        case REL: arg = format("$%04X", branchTarget()); break;
        case ABS: arg = format("$%04X", operand); break;
        case ABX: arg = format("$%04X,x", operand); break;
        case ABY: arg = format("$%04X,y", operand); break;
        case IND: arg = format("($%04X)", operand); break;
        case IZX: arg = format("($%02X,x)", lo); break;
        case IZY: arg = format("($%02X),y", lo); break;
        }
        std::string s = format("$%04X  %-8s  %s %s", addr, b.c_str(), name.c_str(), arg.c_str());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        return s;
    }
};

bool oneOf(const std::string& s, std::initializer_list<const char*> names)
{
    for (const char* n : names)
        if (s == n) return true;
    return false;
}

bool modeIn(Mode m, std::initializer_list<Mode> modes)
{
    for (Mode x : modes)
        if (m == x) return true;
    return false;
}

// ------------------------------------------------------------------ code in RAM
// (see banked.py's ram_footprint, ram_hash and ram_store_check; must match
// runtime/RamCode.cpp)
bool isRam(int a) { return a >= 0 && (a < 0x2000 || (a >= 0x6000 && a < 0x8000)); }
int ramNorm(int a) { return a < 0x2000 ? a & 0x7ff : a; }

// mem: 64 KB, -1 where the byte isn't known. False: nothing runs at pc, or a
// byte it needs isn't known. instrs come out sorted.
bool ramFootprint(const std::vector<int>& mem, int pc, std::vector<int>& instrs,
                  std::vector<std::pair<int, int>>& runs)
{
    instrs.clear();
    runs.clear();
    if (!isRam(pc)) return false;
    std::vector<uint8_t> foot(0x10000, 0), seen(0x10000, 0);
    std::vector<int> work{pc};
    bool any = false;
    while (!work.empty())
    {
        int at = work.back();
        work.pop_back();
        while (isRam(at) && !seen[at])
        {
            seen[at] = 1;
            if (mem[at] < 0) return false;
            foot[at] = 1;
            int op = mem[at];
            const OpInfo& info = opcodes()[op];
            int n = info.valid ? 1 + kOperandSize[info.mode] : 0;
            if (n == 0 || !isRam(at + n - 1)) break;
            for (int k = 1; k < n; k++)
            {
                if (mem[at + k] < 0) return false;
                foot[at + k] = 1;
            }
            instrs.push_back(at);
            if (at == pc) any = true;
            int operand = n > 1 ? (mem[at + 1] | (n > 2 ? mem[at + 2] << 8 : 0)) : 0;
            int nxt = at + n;
            if ((op & 0x1f) == 0x10)
                work.push_back((nxt + ((operand & 0xff) ^ 0x80) - 0x80) & 0xffff);
            else if (op == 0x4c)
                nxt = operand;
            else if (op == 0x20)
                work.push_back(operand);
            else if (op == 0x6c || op == 0x60 || op == 0x40 || op == 0x00)
                break;
            at = nxt;
        }
    }
    if (!any) return false;
    std::sort(instrs.begin(), instrs.end());
    for (int a = 0; a < 0x10000; a++)
    {
        if (!foot[a]) continue;
        if (!runs.empty() && runs.back().first + runs.back().second == a)
            runs.back().second++;
        else
            runs.push_back({a, 1});
    }
    return true;
}

uint64_t ramHash(int pc, const std::vector<std::pair<int, int>>& runs, const std::vector<int>& mem)
{
    uint64_t h = 0xcbf29ce484222325ull;
    auto mix = [&](int b) { h = (h ^ (uint64_t)(b & 0xff)) * 0x100000001b3ull; };
    mix(pc & 0xff);
    mix(pc >> 8);
    for (auto& r : runs)
    {
        mix(r.first & 0xff);
        mix(r.first >> 8);
        mix(r.second & 0xff);
        mix(r.second >> 8);
        for (int a = r.first; a < r.first + r.second; a++) mix(mem[a]);
    }
    return h;
}

// A group of code in RAM: pieces that agree on every byte they share
struct RamGroup
{
    std::vector<int> mem = std::vector<int>(0x10000, -1);
    std::vector<std::pair<int, uint64_t>> images;     // (pc, hash) from the code record
    std::deque<Ins> store;
    std::map<int, const Ins*> code;                    // address -> instruction
    std::set<int> watch;                               // its bytes (ramNorm)
    struct Entry { int pc; std::vector<std::pair<int, int>> runs; uint64_t hash; };
    std::vector<Entry> entries;
};

// Can this instruction change the group's own code or switch the WRAM bank?
bool ramStoreCheck(const Ins& ins, const RamGroup& group)
{
    if (!oneOf(ins.name, {"sta", "stx", "sty", "inc", "dec", "asl", "lsr", "rol", "ror"}) || ins.mode == ACC ||
        ins.mode == IMP)
        return false;
    if (ins.mode == IZX || ins.mode == IZY) return true;
    std::vector<int> span;
    if (ins.mode == ZP || ins.mode == ABS)
        span = {ins.operand};
    else if (ins.mode == ZPX || ins.mode == ZPY)
        for (int a = 0; a < 0x100; a++) span.push_back(a);
    else
        for (int k = 0; k < 0x100; k++) span.push_back((ins.operand + k) & 0xffff);
    for (int a : span)
    {
        if (isRam(a))
        {
            if (group.watch.count(ramNorm(a))) return true;
        }
        else if (a >= 0x4020)
            return true;
    }
    return false;
}

// ------------------------------------------------------------------ disassembler
struct Disassembler
{
    const Rom& rom;
    std::deque<Ins> store;                       // owns the instructions (stable addresses)
    std::unordered_map<int64_t, const Ins*> code;
    std::vector<const Ins*> order;               // in the order they were found
    std::map<int, std::set<int>> entries;        // chunk -> entered from outside
    std::map<int, std::set<int>> targets;        // chunk -> local jump/branch targets
    std::set<int64_t> traced;                    // (chunk, addr) that ran in the recorder
    std::map<int, std::set<int>> tracedEntries;  // addr -> chunks it was entered in
    std::map<int, std::set<std::pair<int, int>>> unresolved;
    std::vector<std::string> notes;
    struct Work { int chunk, addr; };
    std::vector<Work> work;
    std::unordered_map<int64_t, const Ins*> ends;
    std::unordered_map<int64_t, bool> engines;
    std::map<int64_t, std::set<std::string>> dataUses;   // (chunk, addr) -> what the recorder saw it used as
    std::map<long, int> tileUses;                         // CHR tile -> 1 background, 2 sprite
    std::set<int64_t> sureEntries;                        // vectors, [code] entries, the code record's
    std::unordered_set<int64_t> touch;                    // code that can reach a bank register store
    size_t touchSize = (size_t)-1;
    std::map<std::pair<int, uint64_t>, std::map<int, int>> ramImages;   // code in RAM ("R" lines)
    std::vector<RamGroup> ramGroups;                                    // see prepareRam

    explicit Disassembler(const Rom& r) : rom(r) {}

    const Ins* at(int chunk, int addr) const
    {
        auto it = code.find(key(chunk, addr));
        return it == code.end() ? nullptr : it->second;
    }
    bool isTraced(int chunk, int addr) const { return traced.count(key(chunk, addr)) != 0; }
    const std::set<int>& tracedChunks(int addr) const
    {
        static const std::set<int> none;
        auto it = tracedEntries.find(addr);
        return it == tracedEntries.end() ? none : it->second;
    }

    // ------------------------------------------------------------ inputs
    static bool parseInt(const std::string& s, int base, long& out)
    {
        std::string t = s;
        if (base == 16 && t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t = t.substr(2);
        if (t.empty()) return false;
        char* end = nullptr;
        out = std::strtol(t.c_str(), &end, base);
        return end && *end == '\0';
    }

    void loadTrace(const std::string& path, std::ostream& log)
    {
        std::string text;
        if (!readText(path, text)) return;
        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line))
        {
            std::istringstream ls(line);
            std::vector<std::string> f;
            std::string w;
            while (ls >> w) f.push_back(w);
            if (f.size() >= 3 && f[0] == "R")
            {
                loadRamLine(f);
                continue;
            }
            if (f.size() >= 4 && (f[0] == "D" || f[0] == "T"))
            {
                // (only standalone builds use these: GameRom.cpp's comments)
                long a, b;
                if (!parseInt(f[1], f[0] == "D" ? 10 : 16, a) || !parseInt(f[2], f[0] == "D" ? 16 : 10, b)) continue;
                if (f[0] == "D" && a >= 0 && a < rom.chunks) dataUses[key((int)a, (int)b)].insert(f[3]);
                else if (f[0] == "T" && a >= 0) tileUses[a] |= (int)(b & 3);
                continue;
            }
            if (f.size() != 3 || (f[0] != "C" && f[0] != "E")) continue;
            long chunk, addr;
            if (!parseInt(f[1], 10, chunk) || !parseInt(f[2], 16, addr)) continue;
            if (chunk >= rom.chunks || chunk < 0 || addr < 0 || addr > 0xffffff) continue;
            if (f[0] == "C")
                traced.insert(key((int)chunk, (int)addr));
            else
            {
                tracedEntries[(int)addr].insert((int)chunk);
                sureEntries.insert(key((int)chunk, (int)addr));
                addEntry((int)chunk, (int)addr);
            }
        }
        for (int64_t k : traced) seed((int)(k >> 24), (int)(k & 0xffffff));
        size_t entryCount = 0;
        for (auto& e : tracedEntries) entryCount += e.second.size();
        log << "code record " << path << ": " << traced.size() << " instructions, " << entryCount
            << " entry points\n";
    }

    // R pc hash start:bytes ...: kept when its bytes give the same footprint and hash
    void loadRamLine(const std::vector<std::string>& f)
    {
        long pc;
        if (!parseInt(f[1], 16, pc)) return;
        std::string hs = f[2];
        if (hs.size() > 2 && hs[0] == '0' && (hs[1] == 'x' || hs[1] == 'X')) hs = hs.substr(2);
        if (hs.empty() || hs.size() > 16) return;
        char* end = nullptr;
        uint64_t h = std::strtoull(hs.c_str(), &end, 16);
        if (!end || *end) return;
        std::map<int, int> image;
        for (size_t r = 3; r < f.size(); r++)
        {
            size_t colon = f[r].find(':');
            std::string atText = f[r].substr(0, colon), data = colon == std::string::npos ? "" : f[r].substr(colon + 1);
            long at;
            if (!parseInt(atText, 16, at)) return;
            for (size_t k = 0; k + 1 < data.size(); k += 2)
            {
                long b;
                if (!parseInt(data.substr(k, 2), 16, b)) return;
                long a = at + (long)(k / 2);
                if (a >= 0 && a < 0x10000) image[(int)a] = (int)b;
            }
        }
        std::vector<int> mem(0x10000, -1);
        for (auto& b : image) mem[b.first] = b.second;
        std::vector<int> instrs;
        std::vector<std::pair<int, int>> runs;
        if (!ramFootprint(mem, (int)pc, instrs, runs) || ramHash((int)pc, runs, mem) != h)
        {
            notes.push_back(format("code in RAM at $%04lX (hash %016llX): its bytes in the code record don't give "
                                   "that hash; left out", pc, (unsigned long long)h));
            return;
        }
        ramImages[{(int)pc, h}] = image;
    }

    // Groups the code in RAM, its entry points, and the ROM code it reaches
    void prepareRam()
    {
        std::vector<RamGroup> groups;
        for (auto& img : ramImages)
        {
            RamGroup* into = nullptr;
            for (RamGroup& g : groups)
            {
                bool agree = true;
                for (auto& b : img.second)
                    if (g.mem[b.first] >= 0 && g.mem[b.first] != b.second) { agree = false; break; }
                if (agree) { into = &g; break; }
            }
            if (!into)
            {
                groups.emplace_back();
                into = &groups.back();
            }
            for (auto& b : img.second) into->mem[b.first] = b.second;
            into->images.push_back(img.first);
        }
        for (RamGroup& g : groups)
        {
            std::set<int> addrs;
            std::vector<int> instrs;
            std::vector<std::pair<int, int>> runs;
            for (auto& im : g.images)
            {
                ramFootprint(g.mem, im.first, instrs, runs);
                addrs.insert(instrs.begin(), instrs.end());
                for (auto& r : runs)
                    for (int a = r.first; a < r.first + r.second; a++) g.watch.insert(ramNorm(a));
            }
            for (int a : addrs)
            {
                g.store.emplace_back(g.mem, a);
                g.code[a] = &g.store.back();
            }
            std::set<int> cands;
            for (auto& im : g.images) cands.insert(im.first);
            for (auto& c : g.code)
            {
                const Ins& ins = *c.second;
                if (ins.name == "jsr") cands.insert(ins.next());
                if (isBranch(ins.name)) cands.insert(ins.branchTarget());
                else if ((ins.name == "jmp" || ins.name == "jsr") && ins.mode == ABS) cands.insert(ins.operand);
                if (ramStoreCheck(ins, g)) cands.insert(ins.next());
            }
            for (int pc : cands)
            {
                if (!g.code.count(pc)) continue;
                if (ramFootprint(g.mem, pc, instrs, runs)) g.entries.push_back({pc, runs, ramHash(pc, runs, g.mem)});
            }
            for (auto& c : g.code)
            {
                const Ins& ins = *c.second;
                int target;
                if (isBranch(ins.name)) target = ins.branchTarget();
                else if ((ins.name == "jmp" || ins.name == "jsr") && ins.mode == ABS) target = ins.operand;
                else continue;
                if (target >= 0x8000) ramRomTarget(ins.addr, target);
            }
        }
        ramGroups = std::move(groups);
    }

    // The chunks a ROM address seen from code in RAM can be in; false: it depends on the banks
    bool ramRomChunks(int target, std::vector<int>& chunks) const
    {
        chunks.clear();
        if (!rom.prgSwitchable)
        {
            if (rom.addrOk(0, target)) chunks.push_back(0);
            return true;
        }
        if (rom.uxromLike && target >= 0xc000) { chunks.push_back(rom.fixed); return true; }
        if (rom.mapper == 9 && target >= 0xa000) { chunks.push_back(rom.fixed); return true; }
        if (rom.mmc3 && target >= 0xe000) { chunks.push_back(rom.chunks - 1); return true; }
        return false;
    }

    void ramRomTarget(int src, int target)
    {
        std::vector<int> chunks;
        if (!ramRomChunks(target, chunks))
        {
            unresolved[target].insert({-1, src});
            const std::set<int>& t = tracedChunks(target);
            chunks.assign(t.begin(), t.end());
            for (int c : copies(target)) addEntry(c, target);
        }
        for (int c : chunks)
            if (rom.addrOk(c, target) && isOpcode(rom.byte(c, target)))
            {
                sureEntries.insert(key(c, target));
                addEntry(c, target);
            }
    }

    static std::string trim(const std::string& s)
    {
        size_t a = 0, b = s.size();
        while (a < b && std::isspace((unsigned char)s[a])) a++;
        while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
        return s.substr(a, b - a);
    }

    void loadIni(const std::string& path)
    {
        std::string text;
        if (!readText(path, text)) return;
        std::istringstream lines(text);
        std::string raw, section;
        bool haveSection = false;
        while (std::getline(lines, raw))
        {
            std::string line = raw.substr(0, raw.find(';'));
            line = trim(line.substr(0, line.find('#')));
            if (line.empty()) continue;
            if (line.size() >= 3 && line.front() == '[' && line.back() == ']')
            {
                std::string name = line.substr(1, line.size() - 2);
                bool word = !name.empty();
                for (unsigned char ch : name)
                    if (!(std::isalnum(ch) || ch == '_' || ch >= 0x80)) word = false;
                if (word)
                {
                    section = name;
                    for (auto& ch : section) ch = (char)std::tolower((unsigned char)ch);
                    haveSection = true;
                    continue;
                }
            }
            if (!haveSection || section != "code") continue;
            // "3:$8A40", "$C123", or "$C090 = $C0A6" (start used)
            size_t p = 0;
            long chunk = -1;
            {
                size_t q = 0;
                while (q < line.size() && std::isdigit((unsigned char)line[q])) q++;
                if (q > 0)
                {
                    size_t r = q;
                    while (r < line.size() && std::isspace((unsigned char)line[r])) r++;
                    if (r < line.size() && line[r] == ':')
                    {
                        chunk = std::strtol(line.substr(0, q).c_str(), nullptr, 10);
                        r++;
                        while (r < line.size() && std::isspace((unsigned char)line[r])) r++;
                        p = r;
                    }
                }
            }
            if (p < line.size() && line[p] == '$') p++;
            if (p + 4 > line.size()) continue;
            bool hex = true;
            for (size_t k = p; k < p + 4; k++)
                if (!std::isxdigit((unsigned char)line[k])) hex = false;
            if (!hex) continue;
            int addr = (int)std::strtol(line.substr(p, 4).c_str(), nullptr, 16);
            std::vector<int> chunks;
            if (chunk >= 0)
            {
                if (chunk >= rom.chunks) continue;    // (banked.py fails on these)
                chunks.push_back((int)chunk);
            }
            else
            {
                for (int c = 0; c < rom.chunks; c++)
                    if (rom.addrOk(c, addr)) chunks.push_back(c);
                if ((rom.uxromLike && addr >= 0xc000) || (rom.mapper == 9 && addr >= 0xa000))
                    chunks = {rom.fixed};
            }
            for (int c : chunks)
            {
                sureEntries.insert(key(c, addr));
                addEntry(c, addr);
            }
        }
    }

    void addVectors()
    {
        std::vector<int> chunkList;
        if (rom.mapper == 7)
            for (int c = 0; c < rom.chunks; c++) chunkList.push_back(c);
        else
            chunkList.push_back(rom.powerOnChunk());
        for (int c : chunkList)
        {
            // IRQ too where the mapper makes them (MMC3, MMC5, the Mappers.cpp boards)
            std::vector<int> vectors = rom.mapper == 5 || rom.ext || rom.mmc3 ? std::vector<int>{0xfffa, 0xfffc, 0xfffe}
                                                       : std::vector<int>{0xfffa, 0xfffc};
            for (int vec : vectors)
            {
                int addr = rom.byte(c, vec) | (rom.byte(c, vec + 1) << 8);
                if (rom.addrOk(c, addr))
                {
                    sureEntries.insert(key(c, addr));
                    addEntry(c, addr);
                }
            }
        }
    }

    // ------------------------------------------------------------ tracing
    void addEntry(int chunk, int addr)
    {
        if (rom.addrOk(chunk, addr))
        {
            entries[chunk].insert(addr);
            seed(chunk, addr);
        }
    }

    void seed(int chunk, int addr)
    {
        if (!at(chunk, addr) && rom.addrOk(chunk, addr)) work.push_back({chunk, addr});
    }

    void run()
    {
        while (!work.empty())
        {
            Work w = work.back();
            work.pop_back();
            int chunk = w.chunk, addr = w.addr;
            for (;;)
            {
                if (at(chunk, addr) || !rom.addrOk(chunk, addr)) break;
                if (!isOpcode(rom.byte(chunk, addr)))
                {
                    if (isTraced(chunk, addr))
                        notes.push_back(format("chunk %d $%04X: undocumented opcode $%02X ran in the recorder",
                                               chunk, addr, rom.byte(chunk, addr)));
                    break;
                }
                Ins ins(rom, chunk, addr);
                if (ins.next() > 0x10000 || !rom.addrOk(chunk, ins.next() - 1) ||
                    !rom.sameWindow(addr, ins.next() - 1))
                    break;
                store.push_back(ins);
                const Ins* p = &store.back();
                code[key(chunk, addr)] = p;
                order.push_back(p);
                if (!follow(*p)) break;
                if (!rom.sameWindow(addr, p->next())) break;
                addr = p->next();
            }
        }
    }

    // ------------------------------------------------------------ tables
    void runToFixpoint()
    {
        for (;;)
        {
            run();
            size_t before = code.size();
            findTables();
            findMmc3Mode();
            findBanks();
            run();
            if (code.size() == before) return;
        }
    }

    // ------------------------------------------------------------ MMC3 banks
    // Tracked values: RAM cells below $800 by address, then these
    enum { REG_A = 0x1000, REG_X, REG_Y, SEL, R6 = 0x1006, R7 };
    typedef std::map<int, int> BankState;

    static int loadReg(const std::string& n)
    {
        return n == "lda" ? REG_A : n == "ldx" ? REG_X : n == "ldy" ? REG_Y : 0;
    }
    static int storeReg(const std::string& n)
    {
        return n == "sta" ? REG_A : n == "stx" ? REG_X : n == "sty" ? REG_Y : 0;
    }
    static void dropCells(BankState& st)
    {
        for (auto it = st.begin(); it != st.end();)
            it = it->first < 0x800 ? st.erase(it) : std::next(it);
    }
    static BankState keepBanks(const BankState& st)
    {
        BankState out;
        for (auto& kv : st)
            if (kv.first == R6 || kv.first == R7 || kv.first == SEL) out.insert(kv);
        return out;
    }

    // The MMC3 bank register (R6 or R7) that maps the window target is in,
    // or 0 (a fixed window)
    int mmc3WindowReg(int target) const
    {
        int w = target & 0xe000;
        if (w == 0xa000) return R7;
        if (rom.mmc3Mode == 1 && w == 0xc000) return R6;
        if (rom.mmc3Mode == 0 && w == 0x8000) return R6;
        return 0;
    }

    // One instruction's effect on the tracked values (registers A X Y, RAM
    // cells, and the MMC3 bank select / R6 / R7)
    void bankStep(const Ins& ins, BankState& st) const
    {
        const std::string& n = ins.name;
        Mode m = ins.mode;
        if (int r = loadReg(n))
        {
            if (m == IMM) st[r] = ins.lo;
            else if ((m == ZP || m == ABS) && ins.operand < 0x800 && st.count(ins.operand)) st[r] = st[ins.operand];
            else st.erase(r);
            return;
        }
        if (int r = storeReg(n))
        {
            auto it = st.find(r);
            bool known = it != st.end();
            int v = known ? it->second : 0;
            if ((m == ZP || m == ABS) && ins.operand < 0x800)
            {
                if (known) st[ins.operand] = v;
                else st.erase(ins.operand);
            }
            else if (m == ABS && ins.operand >= 0x8000 && ins.operand <= 0x9fff)
            {
                if ((ins.operand & 1) == 0)                    // bank select
                {
                    if (known) st[SEL] = v & 7;
                    else st.erase(SEL);
                }
                else                                           // bank data
                {
                    auto sel = st.find(SEL);
                    if (sel == st.end())
                    {
                        st.erase(R6);
                        st.erase(R7);
                    }
                    else if (sel->second == 6 || sel->second == 7)
                    {
                        int reg = sel->second == 6 ? R6 : R7;
                        if (known) st[reg] = v % rom.chunks;
                        else st.erase(reg);
                    }
                }
            }
            else if (modeIn(m, {ZPX, ZPY, ABX, ABY, IZX, IZY}))
                dropCells(st);                                 // an indexed store: which cell is unknown
            return;
        }
        if (oneOf(n, {"tax", "tay", "txa", "tya"}))
        {
            int src = n == "tax" || n == "tay" ? REG_A : n == "txa" ? REG_X : REG_Y;
            int dst = n == "tax" ? REG_X : n == "tay" ? REG_Y : REG_A;
            auto it = st.find(src);
            if (it != st.end()) st[dst] = it->second;
            else st.erase(dst);
            return;
        }
        if (oneOf(n, {"inc", "dec", "asl", "lsr", "rol", "ror"}) && m != ACC)
        {
            if (m == ZP || m == ABS) st.erase(ins.operand);
            else dropCells(st);
            return;
        }
        if (oneOf(n, {"adc", "sbc", "and", "ora", "eor", "asl", "lsr", "rol", "ror", "pla"})) st.erase(REG_A);
        if (oneOf(n, {"inx", "dex", "tsx"})) st.erase(REG_X);
        if (oneOf(n, {"iny", "dey"})) st.erase(REG_Y);
    }

    static bool isBankStore(const Ins& ins)
    {
        return storeReg(ins.name) && ins.mode == ABS && ins.operand >= 0x8000 && ins.operand <= 0x9fff;
    }

    // Can code from (chunk, addr) on, or a routine it calls, write the MMC3
    // bank registers before it returns? (What's known of it: unknown calls
    // count as no.) Worked out once for all the code found: walk back from
    // every bank store.
    bool touchesBanks(int chunk, int addr)
    {
        if (touchSize != code.size())
        {
            std::unordered_map<int64_t, std::vector<int64_t>> back;
            touch.clear();
            for (const Ins* insp : order)
            {
                const Ins& ins = *insp;
                int64_t k = key(ins.chunk, ins.addr);
                const std::string& n = ins.name;
                if (isBankStore(ins)) touch.insert(k);
                if (oneOf(n, {"rts", "rti", "brk"}) || (n == "jmp" && ins.mode != ABS)) continue;
                if (n == "jsr" || n == "jmp")
                {
                    int d = rom.resolve(ins.chunk, ins.addr, ins.operand);
                    if (d != NONE) back[key(d, ins.operand)].push_back(k);
                    if (n == "jmp") continue;
                }
                if (isBranch(n)) back[key(ins.chunk, ins.branchTarget())].push_back(k);
                back[key(ins.chunk, ins.next())].push_back(k);
            }
            std::vector<int64_t> pending(touch.begin(), touch.end());
            while (!pending.empty())
            {
                int64_t k = pending.back();
                pending.pop_back();
                auto it = back.find(k);
                if (it == back.end()) continue;
                for (int64_t src : it->second)
                    if (touch.insert(src).second) pending.push_back(src);
            }
            touchSize = code.size();
        }
        return touch.count(key(chunk, addr)) != 0;
    }

    // The state after calling (chunk, addr): a short routine with no
    // branches is run through instruction by instruction (bank switching
    // helpers); for others, what can't be known is dropped
    BankState callEffect(int chunk, int addr, const BankState& st, int depth = 0)
    {
        if (depth < 4)
        {
            BankState sim = st;
            int c = chunk, a = addr;
            for (int n = 0; n < 48; n++)
            {
                const Ins* ins = at(c, a);
                if (!ins || isBranch(ins->name) || oneOf(ins->name, {"rti", "brk"}) ||
                    (ins->name == "jmp" && ins->mode != ABS))
                    break;
                if (ins->name == "rts") return sim;
                if (ins->name == "jsr" || ins->name == "jmp")
                {
                    int d = rom.resolve(ins->chunk, ins->addr, ins->operand);
                    if (d == NONE) break;
                    if (ins->name == "jsr")
                    {
                        sim = callEffect(d, ins->operand, sim, depth + 1);
                        c = ins->chunk;
                        a = ins->next();
                    }
                    else
                    {
                        c = d;
                        a = ins->operand;
                    }
                    continue;
                }
                bankStep(*ins, sim);
                c = ins->chunk;
                a = ins->next();
            }
        }
        if (touchesBanks(chunk, addr)) return BankState();
        return keepBanks(st);
    }

    // MMC3: follow the values the code puts in its bank registers (lda #bank
    // / sta $0720 / jsr SetBank / jsr $A070, say) through the code found so
    // far, and follow calls into a switchable window whose bank is then known
    void findBanks()
    {
        if (!rom.mmc3 || rom.mmc3Mode == NONE) return;
        std::unordered_map<int64_t, BankState> state;   // merged by keeping what agrees
        std::vector<int64_t> pending;
        auto flow = [&](int c, int a, const BankState& st) {
            int64_t k = key(c, a);
            if (!at(c, a)) return;
            auto it = state.find(k);
            if (it == state.end())
            {
                state.emplace(k, st);
                pending.push_back(k);
                return;
            }
            BankState merged;
            for (auto& kv : it->second)
            {
                auto o = st.find(kv.first);
                if (o != st.end() && o->second == kv.second) merged.insert(kv);
            }
            if (merged.size() != it->second.size())
            {
                it->second = merged;
                pending.push_back(k);
            }
        };
        // Every entry starts with nothing known, except the points calls
        // return to (entries too, for the dispatcher): they get the state
        // from the call before them
        std::unordered_set<int64_t> returns;
        for (const Ins* ins : order)
            if (ins->name == "jsr") returns.insert(key(ins->chunk, ins->next()));
        for (int c = 0; c < rom.chunks; c++)
        {
            auto e = entries.find(c);
            if (e == entries.end()) continue;
            for (int a : e->second)
                if (!returns.count(key(c, a))) flow(c, a, BankState());
        }
        for (int64_t k : sureEntries) flow((int)(k >> 24), (int)(k & 0xffffff), BankState());
        while (!pending.empty())
        {
            int64_t k = pending.back();
            pending.pop_back();
            const Ins& ins = *at((int)(k >> 24), (int)(k & 0xffffff));
            BankState st = state[k];
            const std::string& n = ins.name;
            if (n == "jsr" || (n == "jmp" && ins.mode == ABS))
            {
                int d = rom.resolve(ins.chunk, ins.addr, ins.operand);
                if (d == NONE)
                {
                    int reg = mmc3WindowReg(ins.operand);
                    auto it = reg ? st.find(reg) : st.end();
                    if (it != st.end()) d = it->second;
                }
                if (n == "jmp")
                {
                    if (d != NONE) flow(d, ins.operand, st);
                    continue;
                }
                BankState after;
                if (d != NONE)
                {
                    flow(d, ins.operand, st);
                    after = callEffect(d, ins.operand, st);
                }
                else
                    after = keepBanks(st);
                flow(ins.chunk, ins.next(), after);
                continue;
            }
            if (oneOf(n, {"rts", "rti", "brk", "jmp"})) continue;
            bankStep(ins, st);
            if (isBranch(n)) flow(ins.chunk, ins.branchTarget(), st);
            flow(ins.chunk, ins.next(), st);
        }
        // The calls whose bank is known once the states have settled
        std::vector<int64_t> keys;
        for (auto& kv : state) keys.push_back(kv.first);
        std::sort(keys.begin(), keys.end());
        for (int64_t k : keys)
        {
            const Ins& ins = *at((int)(k >> 24), (int)(k & 0xffffff));
            if (!(ins.name == "jsr" || (ins.name == "jmp" && ins.mode == ABS))) continue;
            if (rom.resolve(ins.chunk, ins.addr, ins.operand) != NONE) continue;
            int reg = mmc3WindowReg(ins.operand);
            const BankState& st = state[k];
            auto it = reg ? st.find(reg) : st.end();
            if (it == st.end()) continue;
            int bank = it->second, target = ins.operand;
            if (!rom.addrOk(bank, target) || !isOpcode(rom.byte(bank, target))) continue;
            if (!entries[bank].count(target))
            {
                entries[bank].insert(target);
                seed(bank, target);
            }
        }
    }

    // MMC3: the PRG mode is bit 6 of the bank select ($8000) writes. When
    // every write of a constant found so far agrees, the second-to-last bank
    // has a fixed window, and calls into it that waited for a bank known only
    // at run time can be followed.
    void findMmc3Mode()
    {
        if (!rom.mmc3 || rom.mmc3Mode != NONE) return;
        std::set<int> modes;
        for (const Ins* ins : order)
        {
            const char* loader = ins->name == "sta" ? "lda" : ins->name == "stx" ? "ldx" : ins->name == "sty" ? "ldy" : nullptr;
            if (!loader || ins->mode != ABS || ins->operand < 0x8000 || ins->operand > 0x9fff || (ins->operand & 1))
                continue;
            for (const Ins* prev : window(*ins, 8))
            {
                if (prev->name == loader)
                {
                    if (prev->mode == IMM) modes.insert((prev->lo >> 6) & 1);
                    break;
                }
                if (oneOf(prev->name, {"pla", "txa", "tya", "tax", "tay", "inx", "iny", "dex", "dey",
                                       "adc", "sbc", "and", "ora", "eor", "asl", "lsr", "rol", "ror"}))
                    break;
            }
        }
        if (modes.size() != 1) return;
        rom.mmc3Mode = *modes.begin();
        // Calls waiting for a run-time bank that now land in the fixed one
        auto pendingCalls = unresolved;
        for (auto& u : pendingCalls)
            for (auto& caller : u.second)
            {
                int dest = rom.resolve(caller.first, caller.second, u.first);
                if (dest == NONE) continue;
                if (dest == caller.first) targets[dest].insert(u.first);
                else entries[dest].insert(u.first);
                seed(dest, u.first);
            }
    }

    std::vector<const Ins*> window(const Ins& ins, int count = 16) const
    {
        std::vector<const Ins*> out;
        const Ins* atIns = &ins;
        for (int k = 0; k < count; k++)
        {
            auto it = ends.find(key(atIns->chunk, atIns->addr));
            if (it == ends.end()) break;
            const Ins* prev = it->second;
            if (isBranch(prev->name) || oneOf(prev->name, {"jmp", "jsr", "rts", "rti", "brk"})) break;
            out.push_back(prev);
            atIns = prev;
        }
        return out;
    }

    static const Ins* loaderOf(const Ins* storeIns, const std::vector<const Ins*>& before, size_t from)
    {
        for (size_t k = from; k < before.size(); k++)
        {
            const Ins* ins = before[k];
            if (ins == storeIns) continue;
            if (ins->name == "lda") return ins;
            if (oneOf(ins->name, {"pla", "txa", "tya", "adc", "sbc", "and", "ora", "eor", "asl", "lsr", "rol", "ror"}) &&
                modeIn(ins->mode, {IMP, ACC, IMM, ZP, ABS, ABX, ABY, ZPX, IZY, IZX}))
            {
                if (!oneOf(ins->name, {"asl", "lsr", "rol", "ror"}) || ins->mode == ACC) return nullptr;
            }
        }
        return nullptr;
    }

    // How much the index register (Y for abs,y) went up between the loads
    // of lo and hi (before: nearest first)
    static int indexSteps(const std::vector<const Ins*>& before, const Ins* lo, const Ins* hi)
    {
        const char* up = lo->mode == ABY ? "iny" : "inx";
        const char* down = lo->mode == ABY ? "dey" : "dex";
        size_t a = std::find(before.begin(), before.end(), lo) - before.begin();
        size_t b = std::find(before.begin(), before.end(), hi) - before.begin();
        if (a > b) std::swap(a, b);
        int n = 0;
        for (size_t k = a + 1; k < b; k++) n += (before[k]->name == up) - (before[k]->name == down);
        return n;
    }

    // The table's size in bytes when the index is masked first (and #$7f /
    // tay): the mask + 1; 0 when it isn't seen
    static int indexLimit(const std::vector<const Ins*>& before, const Ins* load)
    {
        const char* reg = load->mode == ABY ? "tay" : "tax";
        size_t k = std::find(before.begin(), before.end(), load) - before.begin();
        for (size_t i = k + 1; i < before.size(); i++)
        {
            if (before[i]->name != reg) continue;
            // the and that set A (stores and the like in between leave A alone)
            for (size_t j = i + 1; j < before.size(); j++)
            {
                const Ins* prev = before[j];
                if (prev->name == "and" && prev->mode == IMM) return prev->lo + 1;
                if (!oneOf(prev->name, {"sta", "stx", "sty", "ldx", "ldy", "clc", "sec", "cld", "php"})) return 0;
            }
            return 0;
        }
        return 0;
    }

    // limit: the table's size in bytes, when the code shows it (0: not known)
    void tableEntries(const Ins& ins, int loBase, int hiBase, int adjust = 0, int size = 0)
    {
        int chunk = ins.chunk;
        int loChunk = rom.resolve(chunk, ins.addr, loBase);
        int hiChunk = rom.resolve(chunk, ins.addr, hiBase);
        if (loChunk == NONE || hiChunk == NONE) return;
        int step, limit;
        if (hiBase == loBase + 1) { step = 2; limit = 128; }
        else if (hiBase - loBase > 0 && hiBase - loBase <= 128) { step = 1; limit = hiBase - loBase; }
        else if (loBase - hiBase > 0 && loBase - hiBase <= 128) { step = 1; limit = loBase - hiBase; }
        else { step = 1; limit = 64; }
        if (size) limit = std::min(limit, std::max(1, size / step));
        for (int k = 0; k < limit; k++)
        {
            int la = loBase + k * step, ha = hiBase + k * step;
            if (!(rom.addrOk(loChunk, la) && rom.addrOk(hiChunk, ha))) break;
            int ptr = (rom.byte(loChunk, la) | (rom.byte(hiChunk, ha) << 8)) + adjust;
            int dest = rom.resolve(chunk, ins.addr, ptr);
            if (dest == NONE)
            {
                for (int c : std::set<int>(tracedChunks(ptr))) addEntry(c, ptr);
                continue;
            }
            if (!rom.addrOk(dest, ptr) || !isOpcode(rom.byte(dest, ptr)))
            {
                if (step == 2) break;
                continue;
            }
            addEntry(dest, ptr);
        }
    }

    void constantPointerTargets(const Ins& jmp)
    {
        int ptr = jmp.operand;
        std::map<int, std::set<int>> values = {{ptr, {}}, {ptr + 1, {}}};
        for (const Ins* ins : order)
        {
            const char* loader = ins->name == "sta" ? "lda" : ins->name == "stx" ? "ldx" : ins->name == "sty" ? "ldy" : nullptr;
            if (!loader || !(ins->mode == ZP || ins->mode == ABS) || !values.count(ins->operand)) continue;
            for (const Ins* prev : window(*ins, 4))
            {
                if (prev->name == loader)
                {
                    if (prev->mode == IMM) values[ins->operand].insert(prev->lo);
                    break;
                }
            }
        }
        const std::set<int>& los = values[ptr];
        const std::set<int>& his = values[ptr + 1];
        if (los.empty() || his.empty() || los.size() * his.size() > 256) return;
        for (int hi : his)
            for (int lo : los)
            {
                int target = (hi << 8) | lo;
                int dest = rom.resolve(jmp.chunk, jmp.addr, target);
                if (dest == NONE)
                {
                    for (int c : std::set<int>(tracedChunks(target))) addEntry(c, target);
                }
                else if (rom.addrOk(dest, target) && isOpcode(rom.byte(dest, target)))
                    addEntry(dest, target);
            }
    }

    void findTables()
    {
        ends.clear();
        for (const Ins* ins : order) ends[key(ins->chunk, ins->next())] = ins;
        std::vector<const Ins*> snapshot = order;
        for (const Ins* insp : snapshot)
        {
            const Ins& ins = *insp;
            if (ins.name == "jmp" && ins.mode == IND && ins.operand < 0x8000)
            {
                std::vector<const Ins*> before = window(ins);
                std::map<int, const Ins*> stores;
                for (const Ins* b : before)
                    if (b->name == "sta" && (b->mode == ZP || b->mode == ABS) &&
                        (b->operand == ins.operand || b->operand == ins.operand + 1))
                        stores.emplace(b->operand, b);
                if (stores.size() == 2)
                {
                    size_t k = std::find(before.begin(), before.end(), stores[ins.operand]) - before.begin();
                    const Ins* lo = loaderOf(stores[ins.operand], before, k);
                    k = std::find(before.begin(), before.end(), stores[ins.operand + 1]) - before.begin();
                    const Ins* hi = loaderOf(stores[ins.operand + 1], before, k);
                    if (lo && hi && lo->mode == hi->mode && (lo->mode == ABX || lo->mode == ABY) &&
                        lo->operand >= 0x8000 && hi->operand >= 0x8000)
                    {
                        int loBase = lo->operand, hiBase = hi->operand;
                        // lda table,y / sta ptr / iny / lda table,y / sta ptr+1:
                        // one interleaved table, the index stepped between
                        if (lo != hi && loBase == hiBase) hiBase += indexSteps(before, lo, hi);
                        tableEntries(ins, loBase, hiBase, 0, indexLimit(before, lo));
                    }
                }
                constantPointerTargets(ins);
            }
            else if (ins.name == "pha")
            {
                std::vector<const Ins*> before = window(ins, 6);
                const Ins* ldaLo = !before.empty() && before[0]->name == "lda" ? before[0] : nullptr;
                if (!ldaLo || before.size() < 3 || before[1]->name != "pha" || before[2]->name != "lda") continue;
                const Ins* ldaHi = before[2];
                if (ldaLo->mode == IMM && ldaHi->mode == IMM)
                {
                    int ptr = ((ldaHi->lo << 8) | ldaLo->lo) + 1;
                    int dest = rom.resolve(ins.chunk, ins.addr, ptr);
                    if (dest != NONE) addEntry(dest, ptr);
                }
                else if (ldaLo->mode == ldaHi->mode && (ldaLo->mode == ABX || ldaLo->mode == ABY) &&
                         ldaLo->operand >= 0x8000 && ldaHi->operand >= 0x8000)
                    tableEntries(ins, ldaLo->operand, ldaHi->operand, 1);
            }
        }
    }

    void transfer(const Ins& ins, int target)
    {
        int dest = rom.resolve(ins.chunk, ins.addr, target);
        if (dest != NONE)
        {
            if (dest == ins.chunk) targets[dest].insert(target);
            else entries[dest].insert(target);
            seed(dest, target);
        }
        else if (target >= 0x8000)
        {
            // Bank chosen at run time: the banks the recorder saw, and the banks with the same code there
            unresolved[target].insert({ins.chunk, ins.addr});
            for (int c : std::set<int>(tracedChunks(target))) addEntry(c, target);
            for (int c : copies(target)) addEntry(c, target);
        }
    }

    // Other banks with the same routine at target as the first bank the code
    // record entered it in (see banked.py's copies)
    std::vector<int> copies(int target) const
    {
        const std::set<int>& traced = tracedChunks(target);
        if (traced.empty()) return {};
        int k = *traced.begin();
        auto inside = [&](int a) { return rom.addrOk(k, a) && rom.sameWindow(target, a); };
        std::set<int> foot, seen;
        std::vector<int> work{target};
        while (!work.empty())
        {
            int a = work.back();
            work.pop_back();
            while (inside(a) && !seen.count(a))
            {
                if (seen.size() >= 64 || !isOpcode(rom.byte(k, a))) return {};
                seen.insert(a);
                Ins ins(rom, k, a);
                for (int i = 0; i < ins.size; i++)
                    if (!inside(a + i)) return {};
                for (int i = 0; i < ins.size; i++) foot.insert(a + i);
                if (isBranch(ins.name))
                    work.push_back(ins.branchTarget());
                else if (ins.name == "jmp")
                {
                    if (ins.mode != ABS) break;
                    a = ins.operand;
                    continue;
                }
                else if (oneOf(ins.name, {"rts", "rti", "brk"}))
                    break;
                a = ins.next();
            }
        }
        std::vector<int> out;
        for (int c = 0; c < rom.chunks; c++)
        {
            if (traced.count(c)) continue;
            bool same = true;
            for (int a : foot)
                if (!rom.addrOk(c, a) || rom.byte(c, a) != rom.byte(k, a)) { same = false; break; }
            if (same) out.push_back(c);
        }
        return out;
    }

    bool follow(const Ins& ins)
    {
        const std::string& name = ins.name;
        if (isBranch(name))
        {
            targets[ins.chunk].insert(ins.branchTarget());
            seed(ins.chunk, ins.branchTarget());
            return true;
        }
        if (name == "jmp")
        {
            if (ins.mode == ABS) transfer(ins, ins.operand);
            return false;
        }
        if (name == "jsr")
        {
            transfer(ins, ins.operand);
            int ret = ins.next();
            int dest = rom.resolve(ins.chunk, ins.addr, ins.operand);
            if (dest != NONE && isJumpEngine(dest, ins.operand))
            {
                guessPointerTable(ins.chunk, ret);
                return false;
            }
            if (isTraced(ins.chunk, ins.addr) && !isTraced(ins.chunk, ret))
            {
                guessPointerTable(ins.chunk, ret);
                return false;
            }
            entries[ins.chunk].insert(ret);
            return true;
        }
        if (oneOf(name, {"rts", "rti", "brk"})) return false;
        if (endsAfterMapperWrite(ins)) entries[ins.chunk].insert(ins.next());
        return true;
    }

    bool isJumpEngine(int chunk, int addr)
    {
        int64_t k = key(chunk, addr);
        auto it = engines.find(k);
        if (it != engines.end()) return it->second;
        int pulls = 0;
        bool result = false;
        for (int n = 0; n < 32; n++)
        {
            if (!rom.addrOk(chunk, addr) || !isOpcode(rom.byte(chunk, addr))) break;
            Ins ins(rom, chunk, addr);
            if (oneOf(ins.name, {"pha", "php", "jsr", "rts", "rti", "brk"}) || isBranch(ins.name)) break;
            if (ins.name == "pla") pulls++;
            if (ins.name == "jmp")
            {
                result = ins.mode == IND && pulls >= 2;
                break;
            }
            addr = ins.next();
        }
        engines[k] = result;
        return result;
    }

    void guessPointerTable(int chunk, int addr)
    {
        for (int k = 0; k < 128; k++)
        {
            int atAddr = addr + 2 * k;
            if (isTraced(chunk, atAddr) || !rom.addrOk(chunk, atAddr + 1)) break;
            int ptr = rom.byte(chunk, atAddr) | (rom.byte(chunk, atAddr + 1) << 8);
            if (ptr == 0) continue;     // an unused slot
            int dest = rom.resolve(chunk, addr, ptr);
            if (dest == NONE && rom.mmc3 && mmc3WindowReg(ptr))
            {
                // A handler in a switchable window whose bank isn't known
                // here: an unresolved call, for bank tracking
                unresolved[ptr].insert({chunk, addr - 3});
                for (int c : std::set<int>(tracedChunks(ptr))) addEntry(c, ptr);
                continue;
            }
            if (dest == NONE || !rom.addrOk(dest, ptr) || !isOpcode(rom.byte(dest, ptr))) break;
            entries[dest].insert(ptr);
            seed(dest, ptr);
        }
    }

    bool endsAfterMapperWrite(const Ins& ins) const
    {
        if (!rom.prgSwitchable ||
            !oneOf(ins.name, {"sta", "stx", "sty", "inc", "dec", "asl", "lsr", "rol", "ror"}))
            return false;
        if (!(ins.mode == ABS || ins.mode == ABX || ins.mode == ABY)) return false;
        int reach = ins.mode == ABS ? 0 : 0xff;
        if (rom.ext)
        {
            int lo, hi;
            if (extLowPrg(rom.mapper, lo, hi) && ins.operand <= hi && ins.operand + reach >= lo) return true;
            return ins.operand + reach >= 0x8000;
        }
        if (rom.mmc3)
        {
            if (ins.chunk == rom.chunks - 1) return false;
            return ins.operand <= 0x9fff && ins.operand + reach >= 0x8000;
        }
        if (rom.mapper == 5) return ins.operand <= 0x5117 && ins.operand + reach >= 0x5114;
        if (ins.operand < 0x8000) return false;
        if ((rom.uxromLike || rom.mapper == 9) && ins.chunk == rom.fixed) return false;
        if (rom.mapper == 9) return ins.operand <= 0xafff && ins.operand + reach >= 0xa000;
        return true;
    }
};

// ------------------------------------------------------------------ emitter
struct Emitter
{
    Disassembler& dis;
    const Rom& rom;
    int ioLo = 0x2000, ioHi = 0x4017;
    std::set<int> resumePoints;
    std::set<int> labels;
    std::map<int, std::vector<int>> nativeEntries;
    const RamGroup* ram = nullptr;                // writing a group of code in RAM (banked.py's RamEmitter)
    long ramTotal = 0;

    explicit Emitter(Disassembler& d) : dis(d), rom(d.rom)
    {
        if (rom.mapper == 5 || rom.ext) ioHi = 0x5fff;
    }

    static std::string ea(const Ins& ins)
    {
        int lo = ins.lo, w = ins.operand;
        switch (ins.mode)
        {
        case ZP: return format("0x%02x", lo);
        case ZPX: return format("(uint8_t)(0x%02x + registerX)", lo);
        case ZPY: return format("(uint8_t)(0x%02x + registerY)", lo);
        case ABS: return format("0x%04x", w);
        case ABX: return format("(uint16_t)(0x%04x + registerX)", w);
        case ABY: return format("(uint16_t)(0x%04x + registerY)", w);
        case IZX: return format("getMemoryWord((uint8_t)(0x%02x + registerX))", lo);
        case IZY: return format("(uint16_t)(getMemoryWord(0x%02x) + registerY)", lo);
        default: throw ConvertError("ea: bad mode");
        }
    }

    static std::string read(const Ins& ins)
    {
        if (ins.mode == IMM) return format("0x%02x", ins.lo);
        if (ins.mode == ZP || ins.mode == ZPX || ins.mode == ZPY) return "M(" + ea(ins) + ")";
        return "readData(" + ea(ins) + ")";
    }

    bool touchesIo(const Ins& ins) const
    {
        if (ins.mode == ABS || ins.mode == ABX || ins.mode == ABY)
        {
            int base = ins.operand;
            if ((rom.mmc3 || rom.ext) && oneOf(ins.name, {"sta", "stx", "sty"}) && base + 0xff >= 0x8000) return true;
            return (ioLo <= base && base <= ioHi) || (base < ioLo && base + 255 >= ioLo);
        }
        return ins.mode == IZX || ins.mode == IZY;
    }

    bool idleLoop(const Ins& ins) const
    {
        int start;
        if (isBranch(ins.name)) start = ins.branchTarget();
        else if (ins.name == "jmp" && ins.mode == ABS) start = ins.operand;
        else return false;
        if (start > ins.addr) return false;
        if (ram ? !ram->code.count(start) : rom.resolve(ins.chunk, ins.addr, start) != ins.chunk) return false;
        int addr = start;
        while (addr != ins.addr)
        {
            const Ins* body = nullptr;
            if (ram)
            {
                auto it = ram->code.find(addr);
                if (it != ram->code.end()) body = it->second;
            }
            else
                body = dis.at(ins.chunk, addr);
            if (!body) return false;
            if (addr != start && labels.count(addr)) return false;
            if (isBranch(body->name))
            {
                if (start <= body->branchTarget() && body->branchTarget() <= ins.addr) return false;
            }
            else if (!oneOf(body->name, {"lda", "ldx", "ldy", "cmp", "cpx", "cpy", "and", "ora", "eor", "bit", "nop"}))
                return false;
            else if (body->mode == ABS && 0x2000 <= body->operand && body->operand < 0x6000)
                return false;
            else if (!modeIn(body->mode, {IMM, IMP, ZP, ABS}))
                return false;
            addr = body->next();
        }
        return ins.addr == start || !labels.count(ins.addr);
    }

    std::string waitCall(const Ins& ins, int target, int cycles) const
    {
        if (!idleLoop(ins)) return format("tick(%d);", cycles);
        return target == ins.addr ? format("idle(%d, true);", cycles) : format("idle(%d);", cycles);
    }

    std::string gotoLine(const Ins& ins, int target)
    {
        if (ram)
        {
            if (!ram->code.count(target)) return format("return 0x%04x;", target);
            resumePoints.insert(target);
            return format("JUMP(0x%04x, L_%04X);", target, target);
        }
        int dest = rom.resolve(ins.chunk, ins.addr, target);
        if (dest == ins.chunk && dis.at(dest, target))
        {
            resumePoints.insert(target);
            return format("JUMP(0x%04x, L_%04X);", target, target);
        }
        return format("return 0x%04x;", target);
    }

    // C++ lines for one instruction, and whether it falls through
    std::vector<std::string> instruction(const Ins& ins, int pending, bool& falls)
    {
        const std::string& n = ins.name;
        Mode m = ins.mode;
        falls = true;
        if (n == "lda") return {"a = " + read(ins) + ";"};
        if (n == "ldx") return {"x = " + read(ins) + ";"};
        if (n == "ldy") return {"y = " + read(ins) + ";"};
        if (n == "sta") return {"writeData(" + ea(ins) + ", registerA);"};
        if (n == "stx") return {"writeData(" + ea(ins) + ", registerX);"};
        if (n == "sty") return {"writeData(" + ea(ins) + ", registerY);"};
        if (n == "adc") return {"a += " + read(ins) + ";"};
        if (n == "sbc") return {"a -= " + read(ins) + ";"};
        if (n == "and") return {"a &= " + read(ins) + ";"};
        if (n == "ora") return {"a |= " + read(ins) + ";"};
        if (n == "eor") return {"a ^= " + read(ins) + ";"};
        if (n == "cmp") return {"compare(registerA, " + read(ins) + ");"};
        if (n == "cpx") return {"compare(registerX, " + read(ins) + ");"};
        if (n == "cpy") return {"compare(registerY, " + read(ins) + ");"};
        if (n == "bit") return {"bit(" + read(ins) + ");"};
        if (n == "inc") return {"incMem(" + ea(ins) + ");"};
        if (n == "dec") return {"decMem(" + ea(ins) + ");"};
        if (n == "inx") return {"++x;"};
        if (n == "iny") return {"++y;"};
        if (n == "dex") return {"--x;"};
        if (n == "dey") return {"--y;"};
        if (n == "asl") return {m == ACC ? "a <<= 1;" : "aslMem(" + ea(ins) + ");"};
        if (n == "lsr") return {m == ACC ? "a >>= 1;" : "lsrMem(" + ea(ins) + ");"};
        if (n == "rol") return {m == ACC ? "a.rol();" : "rolMem(" + ea(ins) + ");"};
        if (n == "ror") return {m == ACC ? "a.ror();" : "rorMem(" + ea(ins) + ");"};
        if (n == "tax") return {"x = registerA;"};
        if (n == "tay") return {"y = registerA;"};
        if (n == "txa") return {"a = registerX;"};
        if (n == "tya") return {"a = registerY;"};
        if (n == "tsx") return {"x = registerS;"};
        if (n == "txs") return {"registerS = registerX;"};
        if (n == "pha") return {"push(registerA);"};
        if (n == "pla") return {"a = pull();"};
        if (n == "php") return {"push(getP());"};
        if (n == "plp") return {"setP(pull());"};
        if (n == "clc") return {"c = false;"};
        if (n == "sec") return {"c = true;"};
        if (n == "cli") return {"i = false;"};
        if (n == "sei") return {"i = true;"};
        if (n == "clv") return {"v = false;"};
        if (n == "cld") return {"d = false;"};
        if (n == "sed") return {"d = true;"};
        if (n == "nop") return {";"};
        static const std::map<std::string, const char*> conds = {
            {"bpl", "!n"}, {"bmi", "n"}, {"bvc", "!v"}, {"bvs", "v"},
            {"bcc", "!c"}, {"bcs", "c"}, {"bne", "!z"}, {"beq", "z"}};
        auto cond = conds.find(n);
        if (cond != conds.end())
        {
            int t = ins.branchTarget();
            std::string wait = waitCall(ins, t, pending + 3);
            return {format("if (%s) { %s %s }", cond->second, wait.c_str(), gotoLine(ins, t).c_str())};
        }
        falls = false;
        if (n == "jmp")
        {
            if (m == ABS) return {waitCall(ins, ins.operand, pending + 3), gotoLine(ins, ins.operand)};
            return {format("tick(%d);", pending + 5), format("return readWordBug(0x%04x);", ins.operand)};
        }
        if (n == "jsr")
            return {format("tick(%d);", pending + 6), format("push16(0x%04x);", (ins.addr + 2) & 0xffff),
                    gotoLine(ins, ins.operand)};
        if (n == "rts") return {format("tick(%d);", pending + 6), "return (uint16_t)(pull16() + 1);"};
        if (n == "rti") return {format("tick(%d);", pending + 6), "return rti();"};
        if (n == "brk") return {format("tick(%d);", pending + 7), format("return %d;", BRK_RESULT)};
        throw ConvertError("unknown instruction " + n);
    }

    std::string chunkSource(int chunk, int& count)
    {
        std::vector<const Ins*> instructions;
        for (const Ins* ins : dis.order)
            if (ins->chunk == chunk) instructions.push_back(ins);
        std::sort(instructions.begin(), instructions.end(),
                  [](const Ins* a, const Ins* b) { return a->addr < b->addr; });
        std::set<int> addrs;
        for (const Ins* ins : instructions) addrs.insert(ins->addr);
        std::set<int> entrySet;
        for (int a : dis.entries[chunk])
            if (addrs.count(a)) entrySet.insert(a);
        for (int a : dis.targets[chunk])
            if (addrs.count(a)) entrySet.insert(a);
        labels = entrySet;
        for (const Ins* ins : instructions)
        {
            if (isBranch(ins->name)) labels.insert(ins->branchTarget());
            else if ((ins->name == "jmp" || ins->name == "jsr") && ins->mode == ABS) labels.insert(ins->operand);
        }
        for (size_t k = 0; k < instructions.size(); k++)
        {
            int nxt = k + 1 < instructions.size() ? instructions[k + 1]->addr : -1;
            if (instructions[k]->next() != nxt && addrs.count(instructions[k]->next()))
                labels.insert(instructions[k]->next());
        }

        std::vector<std::string> head = {format("// PRG chunk %d: %d instructions", chunk, (int)instructions.size()), "",
                                         "#include \"Game.hpp\"", "",
                                         format("template <> int Engine::chunk<%d>(int pc)", chunk), "{",
                                         std::string(TAB) + "switch (pc)", std::string(TAB) + "{"};
        std::vector<std::string> out;
        resumePoints.clear();
        int pending = 0;
        auto flush = [&](int extra = 0) {
            int total = pending + extra;
            pending = 0;
            if (total) out.push_back(format("%stick(%d);", TAB, total));
        };

        for (size_t k = 0; k < instructions.size(); k++)
        {
            const Ins& ins = *instructions[k];
            if (labels.count(ins.addr))
            {
                flush();
                out.push_back(format("L_%04X:", ins.addr));
            }
            if (touchesIo(ins) && ins.name != "jmp" && ins.name != "jsr") flush();
            bool falls;
            std::vector<std::string> body = instruction(ins, pending, falls);
            for (size_t b = 0; b + 1 < body.size(); b++) out.push_back(TAB + body[b]);
            out.push_back(format("%s%-48s // %s", TAB, body.back().c_str(), ins.text().c_str()));
            if (isBranch(ins.name)) pending += ins.cycles;
            else if (oneOf(ins.name, {"jmp", "jsr", "rts", "rti", "brk"})) pending = 0;
            else pending += ins.cycles;
            if (falls && dis.endsAfterMapperWrite(ins))
            {
                flush();
                out.push_back(format("%sreturn 0x%04x;   // bank may have changed", TAB, ins.next()));
                continue;
            }
            if (falls && !rom.sameWindow(ins.addr, ins.next()))
            {
                flush();
                out.push_back(format("%sreturn 0x%04x;   // next window: whichever bank is mapped there", TAB,
                                     ins.next()));
                continue;
            }
            if (falls)
            {
                int nxt = k + 1 < instructions.size() ? instructions[k + 1]->addr : -1;
                if (ins.next() != nxt)
                {
                    flush();
                    out.push_back(TAB + gotoLine(ins, ins.next()));
                }
            }
        }
        out.push_back("}");
        out.push_back("");
        std::set<int> cases = entrySet;
        for (int r : resumePoints)
            if (labels.count(r)) cases.insert(r);
        nativeEntries[chunk] = std::vector<int>(cases.begin(), cases.end());
        for (int a : cases) head.push_back(format("%scase 0x%04x: goto L_%04X;", TAB, a, a));
        head.push_back(format("%sdefault: return unknownCode(%d, pc);", TAB, chunk));
        head.push_back(std::string(TAB) + "}");
        head.push_back("");
        std::string src;
        std::vector<std::string> all = head;
        all.insert(all.end(), out.begin(), out.end());
        for (size_t k = 0; k < all.size(); k++)
        {
            if (k) src += '\n';
            src += all[k];
        }
        count = (int)instructions.size();
        return src;
    }

    // One function for a group of code in RAM (Engine::ramGroup<N>)
    std::string groupSource(int index, const RamGroup& group, int& count)
    {
        ram = &group;
        std::vector<const Ins*> instructions;
        for (auto& c : group.code) instructions.push_back(c.second);
        std::set<int> entrySet;
        for (auto& e : group.entries) entrySet.insert(e.pc);
        labels = entrySet;
        for (const Ins* ins : instructions)
        {
            if (isBranch(ins->name)) labels.insert(ins->branchTarget());
            else if ((ins->name == "jmp" || ins->name == "jsr") && ins->mode == ABS) labels.insert(ins->operand);
        }
        for (size_t k = 0; k < instructions.size(); k++)
        {
            int nxt = k + 1 < instructions.size() ? instructions[k + 1]->addr : -1;
            if (instructions[k]->next() != nxt && group.code.count(instructions[k]->next()))
                labels.insert(instructions[k]->next());
        }
        for (auto it = labels.begin(); it != labels.end();)
            it = group.code.count(*it) ? std::next(it) : labels.erase(it);
        bool checks = false;
        for (const Ins* ins : instructions)
            if (ramStoreCheck(*ins, group)) checks = true;
        std::string images;
        for (auto& im : group.images) images += (images.empty() ? "" : ", ") + format("$%04X", im.first);
        std::vector<std::string> head = {
            format("// Code the game copies into RAM, group %d: %d instructions,", index, (int)instructions.size()),
            format("// entered at %s (and %d entry points in all)", images.c_str(), (int)entrySet.size()), "",
            "#include \"Game.hpp\"", "", format("template <> int Engine::ramGroup<%d>(int pc)", index), "{"};
        if (checks)
            head.push_back(std::string(TAB) + "const uint32_t gen = ramCodeGen;   // stores into this code: back to the dispatcher");
        head.push_back(std::string(TAB) + "switch (pc)");
        head.push_back(std::string(TAB) + "{");
        std::vector<std::string> out;
        resumePoints.clear();
        int pending = 0;
        auto flush = [&]() {
            int total = pending;
            pending = 0;
            if (total) out.push_back(format("%stick(%d);", TAB, total));
        };
        for (size_t k = 0; k < instructions.size(); k++)
        {
            const Ins& ins = *instructions[k];
            if (labels.count(ins.addr))
            {
                flush();
                out.push_back(format("L_%04X:", ins.addr));
            }
            if (touchesIo(ins) && ins.name != "jmp" && ins.name != "jsr") flush();
            bool falls;
            std::vector<std::string> body = instruction(ins, pending, falls);
            for (size_t b = 0; b + 1 < body.size(); b++) out.push_back(TAB + body[b]);
            out.push_back(format("%s%-48s // %s", TAB, body.back().c_str(), ins.text().c_str()));
            if (isBranch(ins.name)) pending += ins.cycles;
            else if (oneOf(ins.name, {"jmp", "jsr", "rts", "rti", "brk"})) pending = 0;
            else pending += ins.cycles;
            if (falls && ramStoreCheck(ins, group))
            {
                flush();
                out.push_back(format("%sif (ramCodeGen != gen) return 0x%04x;   // the code here may have changed", TAB,
                                     ins.next()));
            }
            if (falls)
            {
                int nxt = k + 1 < instructions.size() ? instructions[k + 1]->addr : -1;
                if (ins.next() != nxt)
                {
                    flush();
                    out.push_back(TAB + gotoLine(ins, ins.next()));
                }
            }
        }
        out.push_back("}");
        out.push_back("");
        for (int a : entrySet) head.push_back(format("%scase 0x%04x: goto L_%04X;", TAB, a, a));
        head.push_back(std::string(TAB) + "default: return interpret(pc);");
        head.push_back(std::string(TAB) + "}");
        head.push_back("");
        std::string src;
        std::vector<std::string> all = head;
        all.insert(all.end(), out.begin(), out.end());
        for (size_t k = 0; k < all.size(); k++)
        {
            if (k) src += '\n';
            src += all[k];
        }
        count = (int)instructions.size();
        ram = nullptr;
        return src;
    }

    // Game.cpp: every entry point into code in RAM, with its footprint and hash
    std::vector<std::string> ramTables() const
    {
        struct Row { int pc, group; size_t first, count; uint64_t hash; };
        std::vector<std::pair<int, int>> runs;
        std::vector<Row> rows;
        for (size_t g = 0; g < dis.ramGroups.size(); g++)
            for (auto& e : dis.ramGroups[g].entries)
            {
                rows.push_back({e.pc, (int)g, runs.size(), e.runs.size(), e.hash});
                runs.insert(runs.end(), e.runs.begin(), e.runs.end());
            }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            return std::tie(a.pc, a.group, a.first, a.count, a.hash) < std::tie(b.pc, b.group, b.first, b.count, b.hash);
        });
        std::vector<std::string> out = {"", "// Code the game copies into RAM: each entry point, the group whose function",
                                        "// translates it, its footprint (runs of bytes) and their hash (runtime/RamCode.cpp)"};
        if (rows.empty())
        {
            out.push_back("const Engine::RamNative kRam = {nullptr, 0, nullptr};");
            return out;
        }
        out.push_back("const Engine::RamRun kRamRuns[] = {");
        for (size_t i = 0; i < runs.size(); i += 8)
        {
            std::string line = "   ";
            for (size_t j = i; j < std::min(i + 8, runs.size()); j++)
                line += format(" {0x%04x, %d},", runs[j].first, runs[j].second);
            out.push_back(line);
        }
        out.push_back("};");
        out.push_back("const Engine::RamEntry kRamEntries[] = {");
        for (const Row& r : rows)
            out.push_back(format("    {0x%04x, %d, %zu, %zu, 0x%016llxull},", r.pc, r.group, r.first, r.count,
                                 (unsigned long long)r.hash));
        out.push_back("};");
        out.push_back(format("const Engine::RamNative kRam = {kRamEntries, %zu, kRamRuns};", rows.size()));
        return out;
    }

    void writeOut(const std::string& path, const std::string& text)
    {
        if (!writeFile(path, text)) throw ConvertError("can't write " + path);
    }

    void write(const std::string& outdir, std::vector<int>& used, long& total)
    {
        if (!makeDirs(outdir)) throw ConvertError("can't make " + outdir);
        std::error_code ec;
        for (auto& e : fs::directory_iterator(toPath(outdir), ec))
        {
            std::string n = fromPath(e.path().filename());
            auto numbered = [&](const char* prefix) {
                size_t p = std::strlen(prefix);
                return n.size() > p + 4 && n.compare(0, p, prefix) == 0 && n.compare(n.size() - 4, 4, ".cpp") == 0 &&
                       std::all_of(n.begin() + p, n.end() - 4, [](char ch) { return std::isdigit((unsigned char)ch); });
            };
            if (numbered("GameChunk") || numbered("GameRam") || n == "GameRom.cpp")
                fs::remove(e.path(), ec);
        }
        used.clear();
        total = 0;
        for (int chunk = 0; chunk < rom.chunks; chunk++)
        {
            int count = 0;
            std::string src = chunkSource(chunk, count);
            if (count == 0) continue;
            used.push_back(chunk);
            total += count;
            writeOut(joinPath(outdir, format("GameChunk%d.cpp", chunk)),
                     "// This is an automatically generated file (converter/banked.py).\n" + src);
        }
        ramTotal = 0;
        for (size_t g = 0; g < dis.ramGroups.size(); g++)
        {
            int count = 0;
            std::string src = groupSource((int)g, dis.ramGroups[g], count);
            ramTotal += count;
            writeOut(joinPath(outdir, format("GameRam%zu.cpp", g)),
                     "// This is an automatically generated file (converter/banked.py).\n" + src);
        }

        std::vector<std::string> game = {
            "// This is an automatically generated file (converter/banked.py).",
            format("// Mapper %d, %d KB PRG in %d chunk(s) of %d KB.", rom.mapper, rom.prgSize / 1024, rom.chunks,
                   rom.chunkSize / 1024),
            "", "#include <cstdio>", "#include <cstdlib>", "", "#include \"Game.hpp\"", ""};
        for (int c : used) game.push_back(format("template <> int Engine::chunk<%d>(int pc);", c));
        for (size_t g = 0; g < dis.ramGroups.size(); g++)
            game.push_back(format("template <> int Engine::ramGroup<%zu>(int pc);", g));
        game.insert(game.end(), {"", "namespace", "{"});
        auto isUsed = [&](int c) { return std::find(used.begin(), used.end(), c) != used.end(); };
        for (int c : used)
        {
            std::string body;
            for (int a : nativeEntries[c]) body += (body.empty() ? "" : ", ") + format("0x%04x", a);
            if (body.empty()) body = "0";
            game.push_back(format("const uint16_t kNative%d[] = {%s};", c, body.c_str()));
        }
        std::string tables, counts;
        for (int c = 0; c < rom.chunks; c++)
        {
            if (c)
            {
                tables += ", ";
                counts += ", ";
            }
            bool has = isUsed(c) && !nativeEntries[c].empty();
            tables += has ? format("kNative%d", c) : "nullptr";
            counts += isUsed(c) ? format("%d", (int)nativeEntries[c].size()) : "0";
        }
        game.push_back(format("const uint16_t* const kNativeTable[%d] = {%s};", rom.chunks, tables.c_str()));
        game.push_back(format("const int kNativeCount[%d] = {%s};", rom.chunks, counts.c_str()));
        game.push_back(format("const Engine::NativeEntries kNative = {%d, kNativeTable, kNativeCount};", rom.chunks));
        for (const std::string& line : ramTables()) game.push_back(line);
        game.push_back("}");
        game.insert(game.end(), {"", "int Engine::runChunk(int chunkIndex, int pc)", "{",
                                 std::string(TAB) + "switch (chunkIndex)", std::string(TAB) + "{"});
        for (int c : used) game.push_back(format("%scase %d: return chunk<%d>(pc);", TAB, c, c));
        const std::string T(TAB), T2 = T + T, T3 = T2 + T;
        game.insert(game.end(), {
            T + "default: return unknownCode(chunkIndex, pc);", T + "}", "}", "",
            "int Engine::runRam(int group, int pc)", "{", T + "switch (group)", T + "{"});
        for (size_t g = 0; g < dis.ramGroups.size(); g++)
            game.push_back(format("%scase %zu: return ramGroup<%zu>(pc);", TAB, g, g));
        game.insert(game.end(), {
            T + "default: return interpret(pc);", T + "}", "}", "",
            "void Engine::code(int mode)", "{",
            T + "interruptUsesStack = true;",
            T + "resumable = true;   // mode 2: continue a loaded save state",
            T + "native = &kNative;",
            T + "ramNative = &kRam;",
            T + "int pc = mode == 2 ? resumePc : readWord(mode == 0 ? 0xfffc : mode == 3 ? 0xfffe : 0xfffa);",
            T + "for (;;)", T + "{",
            T2 + format("if (pc == %d) return;", RTI_RESULT),
            T2 + format("if (pc == %d) { std::fprintf(stderr, \"fatal: BRK\\n\"); std::exit(1); }", BRK_RESULT),
            T2 + "if (mode == 1 && interruptLeft()) continueAsMain(pc);   // NMI returned past its frame",
            T2 + "if (jumpCheck) checkpoint(pc);",
            T2 + "int chunkIndex = pc >= 0x8000 ? chunkFor((uint16_t)pc) : -1;",
            T2 + "int group = chunkIndex < 0 ? findRam(pc) : -1;   // code in RAM: the translation of what's there",
            T2 + "if (group >= 0)",
            T3 + "pc = runRam(group, pc);",
            T2 + "else if (chunkIndex < 0 || !hasNative(chunkIndex, pc))",
            T3 + "pc = interpret(pc);   // code in RAM, or not translated (logged for the next build)",
            T2 + "else",
            T3 + "pc = runChunk(chunkIndex, pc);",
            T + "}", "}", ""});
        std::string gameText;
        for (size_t k = 0; k < game.size(); k++)
        {
            if (k) gameText += '\n';
            gameText += game[k];
        }
        writeOut(joinPath(outdir, "Game.cpp"), gameText);
        writeOut(joinPath(outdir, "GameData.cpp"),
                 "// Banked ROMs read their data straight from the mapped PRG banks.\n"
                 "#include \"Game.hpp\"\n\nvoid Engine::loadConstantData() {}\n");
        writeOut(joinPath(outdir, "GameDataPointers.hpp"),
                 "#ifndef GAMEDATAPOINTERS_HPP\n#define GAMEDATAPOINTERS_HPP\n"
                 "struct GameDataPointers {};\n#endif\n");
        writeOut(joinPath(outdir, "GameConstants.hpp"),
                 "#ifndef GAMECONSTANTS_HPP\n#define GAMECONSTANTS_HPP\n#endif\n");
    }
};

// ------------------------------------------------------------------ standalone
// (see banked.py's precise_nmi, sure_code and write_standalone)
const char* const kReads[] = {"lda", "ldx", "ldy", "adc", "sbc", "and", "ora", "eor", "cmp", "cpx", "cpy",
                              "bit", "inc", "dec", "asl", "lsr", "rol", "ror"};

bool readsMemory(const std::string& name)
{
    return std::find(std::begin(kReads), std::end(kReads), name) != std::end(kReads);
}

int instructionLength(int op)
{
    const OpInfo& info = opcodes()[op & 0xff];
    return info.valid ? 1 + kOperandSize[info.mode] : 0;
}

bool preciseNmi(const Rom& rom)
{
    int c = rom.powerOnChunk();
    int start = rom.byte(c, 0xfffa) | (rom.byte(c, 0xfffb) << 8);
    std::vector<std::pair<int, int>> work = {{c, start}};
    std::set<int64_t> seen;
    int budget = 400;
    while (!work.empty() && budget > 0)
    {
        int pc;
        std::tie(c, pc) = work.back();
        work.pop_back();
        while (rom.addrOk(c, pc) && !seen.count(key(c, pc)) && budget > 0)
        {
            budget--;
            seen.insert(key(c, pc));
            int op = rom.byte(c, pc);
            int n = instructionLength(op);
            if (n == 0 || op == 0x00 || op == 0x40 || op == 0x60 || op == 0x6c) break;
            if (op == 0xba) return true;
            int operand = rom.byte(c, (pc + 1) & 0xffff) | (rom.byte(c, (pc + 2) & 0xffff) << 8);
            if (op == 0x4c)
            {
                int dest = rom.resolve(c, pc, operand);
                if (dest == NONE) break;
                c = dest;
                pc = operand;
                continue;
            }
            if (op == 0x20)
            {
                int dest = rom.resolve(c, pc, operand);
                if (dest != NONE) work.push_back({dest, operand});
            }
            if ((op & 0x1f) == 0x10) work.push_back({c, (pc + 2 + ((operand & 0xff) ^ 0x80) - 0x80) & 0xffff});
            int dest = rom.resolve(c, pc, (pc + n) & 0xffff);
            if (dest == NONE) break;
            c = dest;
            pc += n;
        }
    }
    return false;
}

std::set<int64_t> sureCode(const Disassembler& dis)
{
    const Rom& rom = dis.rom;
    auto targets = [&](const Ins& ins, int target, std::vector<int64_t>& out) {
        int dest = rom.resolve(ins.chunk, ins.addr, target);
        if (dest != NONE)
            out.push_back(key(dest, target));
        else
            for (int c : dis.tracedChunks(target)) out.push_back(key(c, target));
    };
    std::set<int64_t> sure;
    std::vector<int64_t> work;
    std::set<int64_t> seeds(dis.traced);
    seeds.insert(dis.sureEntries.begin(), dis.sureEntries.end());
    for (int64_t k : seeds)
        if (dis.code.count(k)) work.push_back(k);
    while (!work.empty())
    {
        int64_t k = work.back();
        work.pop_back();
        if (!sure.insert(k).second) continue;
        const Ins& ins = *dis.code.at(k);
        int c = ins.chunk;
        std::vector<int64_t> nexts;
        if (isBranch(ins.name))
        {
            nexts.push_back(key(c, ins.branchTarget()));
            if (rom.sameWindow(ins.addr, ins.next())) nexts.push_back(key(c, ins.next()));
        }
        else if (ins.name == "jmp")
        {
            if (ins.mode == ABS) targets(ins, ins.operand, nexts);
        }
        else if (ins.name == "jsr")
        {
            targets(ins, ins.operand, nexts);
            auto e = dis.entries.find(c);
            if (e != dis.entries.end() && e->second.count(ins.next())) nexts.push_back(key(c, ins.next()));
        }
        else if (!oneOf(ins.name, {"rts", "rti", "brk"}))
        {
            if (rom.sameWindow(ins.addr, ins.next())) nexts.push_back(key(c, ins.next()));
        }
        for (int64_t n : nexts)
            if (dis.code.count(n) && !sure.count(n)) work.push_back(n);
    }
    return sure;
}

void writeStandalone(const Disassembler& dis, const std::string& outdir, long& kept, int& tiles)
{
    const Rom& rom = dis.rom;
    long size = rom.prgSize;
    std::vector<uint8_t> code(size, 0), keep(size, 0);
    auto mark = [&](std::vector<uint8_t>& arr, int chunk, int addr) {
        if (rom.addrOk(chunk, addr)) arr[rom.prgOffset(chunk, addr)] = 1;
    };
    for (int64_t k : sureCode(dis))
    {
        const Ins& ins = *dis.code.at(k);
        for (int i = 0; i < ins.size; i++) mark(code, ins.chunk, ins.addr + i);
    }
    for (const Ins* p : dis.order)
    {
        const Ins& ins = *p;
        int w = ins.operand;
        if (w < 0x8000) continue;
        std::vector<int> span;
        if (ins.mode == ABS && readsMemory(ins.name))
            span = {w};
        else if ((ins.mode == ABX || ins.mode == ABY) && readsMemory(ins.name))
            for (int a = w; a < std::min(w + 256, 0x10000); a++) span.push_back(a);
        else if (ins.mode == IND)
            span = {w, (w & 0xff00) | ((w + 1) & 0xff)};
        else
            continue;
        for (int a : span)
        {
            int dest = rom.resolve(ins.chunk, ins.addr, a);
            if (dest != NONE)
                mark(keep, dest, a);
            else
                for (int c = 0; c < rom.chunks; c++) mark(keep, c, a);
        }
    }
    // The same for code in RAM: the ROM data it reads (in whichever bank)
    for (const RamGroup& group : dis.ramGroups)
        for (auto& c : group.code)
        {
            const Ins& ins = *c.second;
            int w = ins.operand;
            if (w < 0x8000) continue;
            std::vector<int> span;
            if (ins.mode == ABS && readsMemory(ins.name))
                span = {w};
            else if ((ins.mode == ABX || ins.mode == ABY) && readsMemory(ins.name))
                for (int a = w; a < std::min(w + 256, 0x10000); a++) span.push_back(a);
            else if (ins.mode == IND)
                span = {w, (w & 0xff00) | ((w + 1) & 0xff)};
            else
                continue;
            for (int a : span)
            {
                std::vector<int> chunks;
                if (dis.ramRomChunks(a, chunks))
                    for (int ch : chunks) mark(keep, ch, a);
                else
                    for (int ch = 0; ch < rom.chunks; ch++) mark(keep, ch, a);
            }
        }
    std::map<long, std::set<std::string>> kinds;
    for (auto& d : dis.dataUses)
    {
        int chunk = (int)(d.first >> 24), addr = (int)(d.first & 0xffffff);
        if (!rom.addrOk(chunk, addr)) continue;
        long o = rom.prgOffset(chunk, addr);
        keep[o] = 1;
        kinds[o].insert(d.second.begin(), d.second.end());
    }

    std::vector<std::pair<long, long>> segments;
    auto dropped = [&](long o) { return code[o] && !keep[o]; };
    for (long o = 0; o < size;)
    {
        if (dropped(o))
        {
            o++;
            continue;
        }
        long start = o;
        while (o < size && !dropped(o) && rom.chunkAt(o) == rom.chunkAt(start)) o++;
        segments.push_back({start, o});
    }
    kept = 0;
    for (auto& s : segments) kept += s.second - s.first;
    tiles = (int)(rom.chr.size() / 16);

    auto where = [&](long offset) {
        long cpu = rom.cpuAddress(offset);
        return cpu >= 0 ? format("$%04lX", cpu) : format("PRG $%05lX", offset);
    };
    std::string header;
    for (size_t k = 0; k < rom.header.size(); k++) header += format(k ? ", 0x%02x" : "0x%02x", rom.header[k]);
    std::vector<std::string> out = {
        "// This is an automatically generated file (converter/banked.py --standalone).",
        "// The cartridge as data, for a standalone build (no ROM file, no 6502 interpreter):",
        "// the iNES header, the PRG bytes that aren't translated code, and the CHR tiles.",
        format("// PRG: %ld of %ld bytes kept (%ld bytes of code are C++ now).", kept, size, size - kept),
        tiles ? format("// CHR: %d tiles.", tiles) : std::string("// CHR: none (the cartridge has CHR RAM)."),
        "", "#include \"Cartridge.hpp\"", "",
        "const uint8_t kCartHeader[16] = {" + header + "};",
        format("const uint32_t kCartPrgSize = 0x%lx;", size),
        format("const uint32_t kCartChrSize = 0x%lx;", (long)rom.chr.size()),
        std::string("const bool kCartPreciseNmi = ") + (preciseNmi(rom) ? "true" : "false") + ";", ""};
    if (!segments.empty())
    {
        out.insert(out.end(), {"// PRG data, in runs of kept bytes. Each line says where its first byte is seen",
                               "// (the CPU address, or the PRG offset where the bank can be in more than one",
                               "// window) and what the recorder saw the line's bytes used as.",
                               "namespace", "{"});
        for (size_t n = 0; n < segments.size(); n++)
        {
            long b = segments[n].first, e = segments[n].second;
            std::string last = where(e - 1);
            if (last.compare(0, 4, "PRG ") == 0) last = last.substr(4);
            out.push_back(format("// chunk %d, %s-%s (%ld bytes)", rom.chunkAt(b), where(b).c_str(), last.c_str(),
                                 e - b));
            out.push_back(format("const uint8_t kPrg%zu[] = {", n));
            for (long i = b; i < e; i += 16)
            {
                long j = std::min(i + 16, e);
                std::string data;
                for (long k = i; k < j; k++) data += format(k > i ? ", 0x%02x" : "0x%02x", rom.prg[k]);
                data += ",";
                std::set<std::string> uses;
                for (long k = i; k < j; k++)
                {
                    auto it = kinds.find(k);
                    if (it != kinds.end()) uses.insert(it->second.begin(), it->second.end());
                }
                std::string line = format("    %-96s// %s", data.c_str(), where(i).c_str());
                if (!uses.empty())
                {
                    line += " ";
                    for (const std::string& u : uses) line += " " + u;
                }
                out.push_back(line);
            }
            out.push_back("};");
        }
        out.insert(out.end(), {"}", "", "const CartSegment kCartPrg[] = {"});
        for (size_t n = 0; n < segments.size(); n++)
            out.push_back(format("    {0x%05lx, %ld, kPrg%zu},", segments[n].first,
                                 segments[n].second - segments[n].first, n));
        out.push_back("};");
        out.push_back(format("const int kCartPrgSegments = %zu;", segments.size()));
    }
    else
    {
        out.push_back("const CartSegment kCartPrg[1] = {{0, 0, nullptr}};");
        out.push_back("const int kCartPrgSegments = 0;");
    }
    out.push_back("");
    if (tiles)
    {
        out.insert(out.end(), {"// CHR ROM: 16 bytes a tile (bit 0 of its 8 rows, then bit 1), drawn here in",
                               "// colors 0-3 ('.' is 0), and how the recorder saw it drawn.",
                               "const uint8_t kCartChr[] = {"});
        static const char* const how[4] = {"", " (background)", " (sprite)", " (background, sprite)"};
        for (int t = 0; t < tiles; t++)
        {
            const uint8_t* b = rom.chr.data() + (size_t)t * 16;
            auto it = dis.tileUses.find(t);
            const char* use = how[it == dis.tileUses.end() ? 0 : it->second & 3];
            bool blank = std::all_of(b, b + 16, [](uint8_t x) { return x == 0; });
            if (blank)
                out.push_back(format("    // tile $%04X  blank%s", t, use));
            else
            {
                out.push_back(format("    // tile $%04X%s", t, use));
                for (int r = 0; r < 8; r++)
                {
                    std::string row;
                    for (int x = 7; x >= 0; x--)
                    {
                        int v = ((b[r] >> x) & 1) | (((b[8 + r] >> x) & 1) << 1);
                        row += v ? (char)('0' + v) : '.';
                    }
                    out.push_back("    //   " + row);
                }
            }
            std::string bytes;
            for (int k = 0; k < 16; k++) bytes += format(k ? ", 0x%02x" : "0x%02x", b[k]);
            out.push_back("    " + bytes + ",");
        }
        out.push_back("};");
    }
    else
        out.push_back("const uint8_t kCartChr[1] = {0};");
    std::string text;
    for (const std::string& line : out) text += line + "\n";
    std::string path = joinPath(outdir, "GameRom.cpp");
    if (!writeFile(path, text)) throw ConvertError("can't write " + path);
}

}  // namespace

bool converterSupports(int mapper)
{
    return mapper <= 5 || mapper == 7 || mapper == 9 || mapper == 118 || mapper == 119 || isExtMapper(mapper);
}

const char* mapperName(int mapper)
{
    switch (mapper)
    {
    case 0: return "NROM";
    case 1: return "MMC1";
    case 2: return "UxROM";
    case 3: return "CNROM";
    case 4: return "MMC3";
    case 5: return "MMC5";
    case 7: return "AxROM";
    case 9: return "MMC2";
    case 11: return "Color Dreams";
    case 13: return "CPROM";
    case 16: case 159: return "Bandai FCG";
    case 18: return "Jaleco SS88006";
    case 19: return "Namco 163";
    case 21: case 23: case 25: return "VRC4";
    case 22: return "VRC2";
    case 24: case 26: return "VRC6";
    case 28: return "Action 53";
    case 30: return "UNROM 512";
    case 32: return "Irem G-101";
    case 33: return "Taito TC0190";
    case 34: return "BNROM / NINA-001";
    case 40: return "NTDEC 2722";
    case 48: return "Taito TC0690";
    case 64: case 158: return "RAMBO-1";
    case 65: return "Irem H3001";
    case 66: return "GxROM";
    case 67: return "Sunsoft-3";
    case 68: return "Sunsoft-4";
    case 69: return "Sunsoft FME-7";
    case 73: return "VRC3";
    case 75: return "VRC1";
    case 76: case 88: case 95: case 154: case 206: return "Namco 108";
    case 80: case 82: case 207: return "Taito X1";
    case 85: return "VRC7";
    case 118: return "TxSROM";
    case 119: return "TQROM";
    case 210: return "Namco 175/340";
    case 228: return "Action 52";
    case 232: return "Camerica Quattro";
    default: return converterSupports(mapper) ? "discrete" : "not supported";
    }
}

ConvertResult convertRom(const ConvertOptions& options, std::ostream& log)
{
    Rom rom(options.rom);
    log << "mapper " << rom.mapper << ": " << rom.prgSize / 1024 << " KB PRG, " << rom.chunks << " chunk(s) of "
        << rom.chunkSize / 1024 << " KB\n";
    Disassembler dis(rom);
    for (const std::string& t : options.traces)
        if (fileExists(t)) dis.loadTrace(t, log);
    if (!options.ini.empty() && fileExists(options.ini)) dis.loadIni(options.ini);
    dis.addVectors();
    dis.prepareRam();
    dis.runToFixpoint();

    Emitter emitter(dis);
    std::vector<int> used;
    long total = 0;
    emitter.write(options.outDir, used, total);
    for (int c = 0; c < rom.chunks; c++)
    {
        long n = 0, t = 0;
        for (const Ins* ins : dis.order)
            if (ins->chunk == c) n++;
        for (int64_t k : dis.traced)
            if ((int)(k >> 24) == c) t++;
        log << format("  chunk %d: %6ld instructions (%ld seen in the code record)\n", c, n, t);
    }
    log << "wrote " << total << " instructions in " << used.size() << " chunk function(s) to " << options.outDir
        << "\n";
    if (!dis.ramGroups.empty())
    {
        size_t images = 0, entries = 0, instructions = 0;
        for (const RamGroup& g : dis.ramGroups)
        {
            images += g.images.size();
            entries += g.entries.size();
            instructions += g.code.size();
        }
        log << "code in RAM: " << images << " piece(s) from the code record, " << instructions << " instructions in "
            << dis.ramGroups.size() << " function(s) (GameRam*.cpp), " << entries << " entry points\n";
    }
    long dataBytes = -1;
    int tiles = 0;
    if (options.standalone)
    {
        writeStandalone(dis, options.outDir, dataBytes, tiles);
        log << "standalone: GameRom.cpp has the game's data: " << dataBytes << " of " << rom.prgSize
            << " PRG bytes (" << rom.prgSize - dataBytes << " bytes of translated code left out), " << tiles
            << " CHR tiles. There is no 6502 interpreter: if the game reaches code that wasn't translated, it "
               "stops with a warning.\n";
    }

    std::map<int, std::set<std::pair<int, int>>> unresolved;
    for (auto& u : dis.unresolved)
        if (dis.tracedChunks(u.first).empty()) unresolved.insert(u);
    if (!unresolved.empty())
    {
        log << "\n" << unresolved.size()
            << " call/jump target(s) in the switchable window whose bank depends on "
               "run time and that the code record never reached. They run interpreted (slower) "
               "until a build includes them: the game logs them to ~/.config/nes2cpp/<game>.trace, "
               "which make reads (list in convert.log):\n";
        for (auto& u : unresolved)
        {
            std::string callers;
            int n = 0;
            for (auto& caller : u.second)
            {
                if (n++ == 4) break;
                callers += (callers.empty() ? "" : ", ") + format("$%04X", caller.second);
            }
            log << format("  $%04X  (from %s)\n", u.first, callers.c_str());
        }
    }
    for (const std::string& note : std::set<std::string>(dis.notes.begin(), dis.notes.end()))
        log << "WARNING: " << note << "\n";
    if (dis.traced.empty())
        log << "\nNo code record: only code reachable from the vectors was found. "
               "Run  make trace ROM=...  and play the game for a much better result.\n";

    ConvertResult result;
    result.mapper = rom.mapper;
    result.chunks = rom.chunks;
    result.chunksWritten = (int)used.size();
    result.instructions = total;
    result.traced = (long)dis.traced.size();
    result.unresolved = (int)unresolved.size();
    result.dataBytes = dataBytes;
    result.tiles = tiles;
    return result;
}

}  // namespace nes2cpp
