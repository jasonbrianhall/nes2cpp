// 6502 interpreter on the Engine's memory map.
//
// Converted games run it for code that has no translation: ROM code the
// converter never found (a bank it couldn't predict, a computed jump), and
// code the game copied into RAM. It hands back to the native code as soon
// as it reaches an address the native code can be entered at. The recorder
// (make trace) runs everything through it.

#include "Engine.hpp"
#include "Interpreter.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

// ---------------------------------------------------------------- code record
namespace
{
CodeLog* activeLog = nullptr;
void saveActiveLog()
{
    if (activeLog) activeLog->save();   // std::exit() from a fatal error still saves
}
}

CodeLog::CodeLog(const std::string& p, bool v) : path(p), verbose(v)
{
    if (FILE* f = std::fopen(path.c_str(), "r"))
    {
        char kind;
        int chunk;
        unsigned address;
        std::string text;
        for (;;)
        {
            // (lines of any length: "R" lines carry the bytes of code in RAM)
            text.clear();
            int ch;
            while ((ch = std::fgetc(f)) != EOF && ch != '\n') text += (char)ch;
            if (ch == EOF && text.empty()) break;
            const char* line = text.c_str();
            if (line[0] == 'R' && line[1] == ' ')
            {
                unsigned pc;
                unsigned long long hash;
                if (std::sscanf(line, "R %x %llx", &pc, &hash) == 2)
                {
                    std::string r(text);
                    while (!r.empty() && (r.back() == '\r' || r.back() == ' ')) r.pop_back();
                    ramImages.emplace(std::make_pair((int)(pc & 0xffff), (uint64_t)hash), r);
                }
                continue;
            }
            char hash[80];
            if (line[0] == '#' && std::sscanf(line, "# rom sha256 %70s", hash) == 1)
            {
                fileRomSha256 = hash;
                continue;
            }
            unsigned arrBase, arrMin, arrMax;
            char arrReg;
            if (line[0] == 'A' && std::sscanf(line, "A %x %c %u %u", &arrBase, &arrReg, &arrMin, &arrMax) == 4)
            {
                array((int)arrBase, arrReg, (int)arrMin);
                array((int)arrBase, arrReg, (int)arrMax);
                continue;
            }
            unsigned tileIndex, tileKind, tileColors;
            if (line[0] == 'T' && std::sscanf(line, "T %x %u %x", &tileIndex, &tileKind, &tileColors) == 3)
            {
                Tile& t = tiles[tileIndex];
                t.kind |= (uint8_t)tileKind;
                if (t.colors.size() < MAX_TILE_PALETTES &&
                    std::find(t.colors.begin(), t.colors.end(), (uint32_t)tileColors) == t.colors.end())
                    t.colors.push_back(tileColors);
            }
            else if ((line[0] == 'D' || line[0] == 'V' || line[0] == 'J') && line[1] == ' ')
            {
                std::string d(line);
                while (!d.empty() && (d.back() == '\n' || d.back() == '\r')) d.pop_back();
                dataUses.insert(d);
            }
            else if (std::sscanf(line, "%c %d %x", &kind, &chunk, &address) == 3 && (kind == 'C' || kind == 'E'))
                (kind == 'E' ? entries : code).insert(key(chunk, (int)address));
        }
        std::fclose(f);
    }
    loaded = code.size();
    ramLoaded = ramImages.size();
    static bool registered = false;
    if (!registered) { std::atexit(saveActiveLog); registered = true; }
    activeLog = this;
}

void CodeLog::setRom(const std::string& sha256)
{
    romSha256 = sha256;
    if (sha256.empty() || fileRomSha256.empty() || fileRomSha256 == sha256)
    {
        if (fileRomSha256 != sha256 && !sha256.empty() && !code.empty()) changed = true;   // stamp an old record
        fileRomSha256 = sha256;
        return;
    }
#ifndef __DJGPP__
    // another ROM's record under this name: keep it (as NAME-<hash>.trace) and start over
    std::string other = path;
    size_t dot = other.rfind(".trace");
    if (dot != std::string::npos && dot + 6 == other.size()) other = other.substr(0, dot);
    other += "-" + fileRomSha256.substr(0, 12) + ".trace";
    std::remove(other.c_str());
    if (std::rename(path.c_str(), other.c_str()) == 0)
        std::fprintf(stderr, "%s was for another ROM: moved to %s\n", path.c_str(), other.c_str());
#endif
    code.clear();
    entries.clear();
    ramImages.clear();
    dataUses.clear();
    tiles.clear();
    arrays.clear();
    loaded = 0;
    ramLoaded = 0;
    changed = false;
    fileRomSha256 = sha256;
}

CodeLog::~CodeLog()
{
    save();
    if (activeLog == this) activeLog = nullptr;
}

void CodeLog::data(int chunk, int address, const char* kind, const char* detail)
{
    char line[96];
    std::snprintf(line, sizeof(line), *detail ? "D %d %04X %s %s" : "D %d %04X %s", chunk, address & 0xffff, kind, detail);
    if (dataUses.insert(line).second) changed = true;
}

void CodeLog::var(int address, const char* kind, const char* detail)
{
    char line[64];
    std::snprintf(line, sizeof(line), *detail ? "V %04X %s %s" : "V %04X %s", address & 0xffff, kind, detail);
    if (dataUses.insert(line).second) changed = true;
}

void CodeLog::call(int chunk, int address, int targetChunk, int target, const char* context)
{
    char line[64];
    std::snprintf(line, sizeof(line), "J %d %04X %d %04X %s", chunk, address & 0xffff, targetChunk, target & 0xffff, context);
    if (dataUses.insert(line).second) changed = true;
}

void CodeLog::array(int base, char reg, int index)
{
    uint32_t k = ((uint32_t)(base & 0xffff) << 8) | (uint8_t)reg;
    auto it = arrays.find(k);
    if (it == arrays.end()) { arrays[k] = {(uint8_t)index, (uint8_t)index}; changed = true; return; }
    if (index < it->second.first) { it->second.first = (uint8_t)index; changed = true; }
    if (index > it->second.second) { it->second.second = (uint8_t)index; changed = true; }
}

void CodeLog::tile(uint32_t index, uint8_t kind, const uint8_t colors[4])
{
    uint32_t c = ((uint32_t)colors[0] << 24) | ((uint32_t)colors[1] << 16) | ((uint32_t)colors[2] << 8) | colors[3];
    Tile& t = tiles[index];
    if ((t.kind | kind) != t.kind) { t.kind |= kind; changed = true; }
    if (t.colors.size() < MAX_TILE_PALETTES && std::find(t.colors.begin(), t.colors.end(), c) == t.colors.end())
    {
        t.colors.push_back(c);
        changed = true;
    }
}

void CodeLog::ram(int address)
{
    if (ramSeen.insert(address).second && verbose)
        std::fprintf(stderr, "recorder: code runs from RAM at $%04X (it's interpreted in the "
                             "converted game)\n", address);
}

bool CodeLog::save()
{
    if (!changed) return true;
    std::string tmp = path + "~";
#ifdef __DJGPP__
    tmp = path.substr(0, path.size() - 1) + "_";   // GAME.TRC -> GAME.TR_
#endif
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); return false; }
    std::fprintf(f, "# nes2cpp code record: C = instruction, E = entry point (chunk, address), R = code in RAM (entry, hash, bytes), "
                    "D = what data was used for, V = what a RAM byte holds, J = a call as it ran, A = RAM array indexes, T = CHR tile drawn (1 background, 2 sprite) and its colors "
                    "(tools/trace2asm.py)\n");
    if (!romSha256.empty()) std::fprintf(f, "# rom sha256 %s\n", romSha256.c_str());
    for (uint32_t k : code) std::fprintf(f, "C %u %04X\n", (unsigned)(k >> 16), (unsigned)(k & 0xffff));
    for (uint32_t k : entries) std::fprintf(f, "E %u %04X\n", (unsigned)(k >> 16), (unsigned)(k & 0xffff));
    for (const auto& r : ramImages) std::fprintf(f, "%s\n", r.second.c_str());
    for (const std::string& d : dataUses) std::fprintf(f, "%s\n", d.c_str());
    for (const auto& a : arrays)
        std::fprintf(f, "A %04X %c %u %u\n", (unsigned)(a.first >> 8), (char)(a.first & 0xff),
                     (unsigned)a.second.first, (unsigned)a.second.second);
    for (const auto& t : tiles)
        for (uint32_t c : t.second.colors)
            std::fprintf(f, "T %X %u %08X\n", (unsigned)t.first, (unsigned)t.second.kind, (unsigned)c);
    bool ok = std::fclose(f) == 0;
    if (ok)
    {
        std::remove(path.c_str());
        ok = std::rename(tmp.c_str(), path.c_str()) == 0;
    }
    if (!ok) { std::remove(tmp.c_str()); std::fprintf(stderr, "cannot write %s\n", path.c_str()); return false; }
    changed = false;
    addedCount = code.size() - loaded;
    ramAddedCount = ramImages.size() - ramLoaded;
    if (verbose)
    {
        size_t dataLines = 0, ramLines = 0, calls = 0;
        for (const std::string& d : dataUses) (d[0] == 'V' ? ramLines : d[0] == 'J' ? calls : dataLines)++;
        size_t drawn = 0, palettes = 0;
        for (const auto& t : tiles) { drawn++; palettes += t.second.colors.size(); }
        std::fprintf(stderr, "recorder: %zu instructions, %zu entry points, %zu pieces of code in RAM, %zu calls, %zu data uses, %zu RAM notes, "
                             "%zu arrays, %zu tiles drawn (%zu palettes) in %s\n",
                     code.size(), entries.size(), ramImages.size(), calls, dataLines, ramLines, arrays.size(), drawn, palettes, path.c_str());
    }
    return true;
}

#ifndef NES2CPP_STANDALONE   // (standalone builds have no interpreter: see interpret() below)
// ---------------------------------------------------------------- decode table
namespace
{
enum Mode : uint8_t { IMP, ACC, IMM, ZP, ZPX, ZPY, REL, ABS, ABX, ABY, IND, IZX, IZY };
enum Mn : uint8_t {
    BAD, LDA, LDX, LDY, STA, STX, STY, ADC, SBC, AND, ORA, EOR, CMP, CPX, CPY, BIT,
    INC, DEC, INX, INY, DEX, DEY, ASL, LSR, ROL, ROR, TAX, TAY, TXA, TYA, TSX, TXS,
    PHA, PLA, PHP, PLP, CLC, SEC, CLI, SEI, CLV, CLD, SED, NOP, JMP, JSR, RTS, RTI, BRK,
    BPL, BMI, BVC, BVS, BCC, BCS, BNE, BEQ
};

struct RawOp { const char* name; const char* mode; int cycles; };
const RawOp rawOps[256] = {
#include "Opcodes.inc"
};

struct Op { Mn mn; Mode mode; uint8_t cycles; };
Op ops[256];

// Recorder data log: where each value came from. A source is the ROM byte
// it was read from, (chunk << 16) | CPU address (never 0, as ROM is at
// $8000+), carried through the registers, RAM, cartridge RAM and the stack,
// so a table copied to RAM and sent to the PPU later still counts.
struct Flow
{
    uint32_t a = 0, x = 0, y = 0, c = 0;   // c: the carry (controller bits are shifted through it)
    uint32_t ram[0x800] = {};
    // The RAM address each register's value was loaded from (NO_RAM: none),
    // to see which variables are copies of PPU/APU/mapper registers
    static constexpr uint16_t NO_RAM = 0xffff;
    uint16_t ra = NO_RAM, rx = NO_RAM, ry = NO_RAM;
    // Sound index: the ROM byte that was the index when a register's value
    // was looked up (lda table,y with y from note data), carried through RAM:
    // when the value reaches a sound register, that byte is music data
    uint32_t ia = 0, ix = 0, iy = 0;
    uint32_t ramIdx[0x800] = {};
    uint32_t wram[0x2000] = {};
    int oamPage = -1;                 // the page last sent with $4014
};
Flow flow;

void initOps()
{
    static const char* names[] = {
        "", "lda", "ldx", "ldy", "sta", "stx", "sty", "adc", "sbc", "and", "ora", "eor", "cmp", "cpx", "cpy", "bit",
        "inc", "dec", "inx", "iny", "dex", "dey", "asl", "lsr", "rol", "ror", "tax", "tay", "txa", "tya", "tsx", "txs",
        "pha", "pla", "php", "plp", "clc", "sec", "cli", "sei", "clv", "cld", "sed", "nop", "jmp", "jsr", "rts", "rti", "brk",
        "bpl", "bmi", "bvc", "bvs", "bcc", "bcs", "bne", "beq"};
    static const char* modes[] = {"imp", "acc", "imm", "zp", "zpx", "zpy", "rel", "abs", "abx", "aby", "ind", "izx", "izy"};
    for (int k = 0; k < 256; k++)
    {
        ops[k] = {BAD, IMP, 0};
        if (!rawOps[k].name) continue;
        for (int m = 1; m < (int)(sizeof(names) / sizeof(names[0])); m++)
            if (std::string(names[m]) == rawOps[k].name) ops[k].mn = (Mn)m;
        for (int m = 0; m < (int)(sizeof(modes) / sizeof(modes[0])); m++)
            if (std::string(modes[m]) == rawOps[k].mode) ops[k].mode = (Mode)m;
        ops[k].cycles = (uint8_t)rawOps[k].cycles;
    }
}
} // namespace
#endif

// ---------------------------------------------------------------- interpreter
bool Engine::hasNative(int chunkIndex, int pc) const
{
    if (!native || chunkIndex < 0 || chunkIndex >= native->chunks || !native->table[chunkIndex]) return false;
    const uint16_t* begin = native->table[chunkIndex];
    const uint16_t* end = begin + native->count[chunkIndex];
    return std::binary_search(begin, end, (uint16_t)pc);
}

#ifdef NES2CPP_STANDALONE
// A standalone build has no 6502 interpreter: reaching code with no
// translation stops the game with a warning (Engine::stopReason; the front
// end shows it). ROM code is logged as an entry point, so the next build
// (standalone or not) translates it and whatever it can reach from there.
int Engine::interpret(int startPc)
{
    uint16_t pc = (uint16_t)startPc;
    int chunkIndex = pc >= 0x8000 ? chunkFor(pc) : -1;
    char text[1024];
    // (in lines that fit an 80-column DOS screen; Windows shows them in a message box)
    if (chunkIndex < 0 && pc >= 0x8000)
        std::snprintf(text, sizeof(text),
                      "The game ran code at $%04X, in cartridge RAM mapped at $8000-$FFFF.\n"
                      "This standalone build has no 6502 interpreter to run it, so the\n"
                      "game stops here. Build it without the standalone option to play it.", pc);
    else if (chunkIndex < 0)
    {
        // Code copied into RAM: what's there now has no translation. Its bytes
        // are logged (with the hash they're known by), so the next build has it.
        bool logged = logRamEntry(pc);
        if (logged) codeLog->save();
        std::snprintf(text, sizeof(text),
                      "The game ran code at $%04X, in RAM, that this build has no\n"
                      "translation for (the game copied it there, and what's there now\n"
                      "wasn't in the code record when it was built). This standalone build\n"
                      "has no 6502 interpreter to run it, so the game stops here.%s%s%s",
                      pc, logged ? "\nThe code is logged in:\n    " : "",
                      logged ? codeLog->file().c_str() : "",
                      logged ? "\nBuild again and it is translated too." : "");
    }
    else
    {
        if (codeLog)
        {
            codeLog->instruction(chunkIndex, pc);
            codeLog->entry(chunkIndex, pc);
            codeLog->save();
        }
        std::snprintf(text, sizeof(text),
                      "The game reached code at $%04X (PRG chunk %d) that wasn't translated.\n"
                      "This standalone build has no 6502 interpreter to run it,\n"
                      "so the game stops here.%s%s%s",
                      pc, chunkIndex, codeLog ? "\nThe address is logged in:\n    " : "",
                      codeLog ? codeLog->file().c_str() : "",
                      codeLog ? "\nBuild again and it is translated too." : "");
    }
    stopReason = text;
    throw Quit{};
}

void Engine::trackData(int, int, uint16_t, uint8_t, uint16_t, uint16_t) {}   // recorder only
#else
int Engine::interpret(int startPc)
{
    static bool initialised = false;
    if (!initialised) { initOps(); initialised = true; }

    uint16_t pc = (uint16_t)startPc;
    bool entered = startPc != resumedAt;   // reached by a non-local transfer (not a loaded state resuming)
    resumedAt = -1;
    int fromChunk = -2;

    for (;;)
    {
        if (inNmi && interruptLeft()) continueAsMain(pc);   // NMI returned past its frame
        if (jumpCheck) checkpoint(pc);   // save state, NMI that left, precise NMI
        int chunkIndex = pc >= 0x8000 ? chunkFor(pc) : -1;
        if (chunkIndex >= 0 && native && hasNative(chunkIndex, pc))
            return pc;            // back to the translated code
        bool ramEntered = chunkIndex < 0 && (entered || fromChunk != -1);   // into RAM from elsewhere
        if (ramEntered && findRam(pc) >= 0)
            return pc;            // code in RAM that has a translation for what's there now
        if (codeLog)
        {
            if (chunkIndex < 0)
            {
                codeLog->ram(pc);
                if (ramEntered) logRamEntry(pc);   // its bytes, so the next build translates it
            }
            else
            {
                codeLog->instruction(chunkIndex, pc);
                if (entered || (fromChunk >= 0 && fromChunk != chunkIndex)) codeLog->entry(chunkIndex, pc);
            }
        }
        entered = false;
        fromChunk = chunkIndex;

        uint8_t opcode = readData(pc);
        const Op& op = ops[opcode];
        if (op.mn == BAD)
        {
            std::fprintf(stderr, "fatal: undocumented opcode $%02X at $%04X (PRG chunk %d)\n",
                         opcode, pc, chunkIndex);
            std::exit(1);
        }

        uint8_t lo = readData((uint16_t)(pc + 1)), hi = readData((uint16_t)(pc + 2));
        uint16_t abs = lo | (hi << 8);
        uint16_t next = pc;
        uint16_t ea = 0;
        switch (op.mode)
        {
        case IMP: case ACC: next += 1; break;
        case IMM: case ZP: case REL: next += 2; ea = lo; break;
        case ZPX: next += 2; ea = (uint8_t)(lo + registerX); break;
        case ZPY: next += 2; ea = (uint8_t)(lo + registerY); break;
        case IZX: next += 2; ea = getMemoryWord((uint8_t)(lo + registerX)); break;
        case IZY: next += 2; ea = (uint16_t)(getMemoryWord(lo) + registerY); break;
        case ABS: case IND: next += 3; ea = abs; break;
        case ABX: next += 3; ea = (uint16_t)(abs + registerX); break;
        case ABY: next += 3; ea = (uint16_t)(abs + registerY); break;
        }
        auto operand = [&]() -> uint8_t { return op.mode == IMM ? lo : readData(ea); };
        if (codeLog && codeLog->tracksData()) trackData(op.mn, op.mode, pc, lo, abs, ea);
        int cycles = op.cycles;
        uint16_t target = next;
        bool nonLocal = false;    // RTS / JMP (ind)
        bool branch = false, cond = false;

        switch (op.mn)
        {
        case LDA: a = operand(); break;
        case LDX: x = operand(); break;
        case LDY: y = operand(); break;
        case STA: writeData(ea, registerA); break;
        case STX: writeData(ea, registerX); break;
        case STY: writeData(ea, registerY); break;
        case ADC: a += operand(); break;
        case SBC: a -= operand(); break;
        case AND: a &= operand(); break;
        case ORA: a |= operand(); break;
        case EOR: a ^= operand(); break;
        case CMP: compare(registerA, operand()); break;
        case CPX: compare(registerX, operand()); break;
        case CPY: compare(registerY, operand()); break;
        case BIT: bit(operand()); break;
        case INC: incMem(ea); break;
        case DEC: decMem(ea); break;
        case INX: ++x; break;
        case INY: ++y; break;
        case DEX: --x; break;
        case DEY: --y; break;
        case ASL: if (op.mode == ACC) a <<= 1; else aslMem(ea); break;
        case LSR: if (op.mode == ACC) a >>= 1; else lsrMem(ea); break;
        case ROL: if (op.mode == ACC) a.rol(); else rolMem(ea); break;
        case ROR: if (op.mode == ACC) a.ror(); else rorMem(ea); break;
        case TAX: x = registerA; break;
        case TAY: y = registerA; break;
        case TXA: a = registerX; break;
        case TYA: a = registerY; break;
        case TSX: x = registerS; break;
        case TXS: registerS = registerX; break;
        case PHA: push(registerA); break;
        case PLA: a = pull(); break;
        case PHP: push(getP()); break;
        case PLP: setP(pull()); break;
        case CLC: c = false; break;
        case SEC: c = true; break;
        case CLI: i = false; break;
        case SEI: i = true; break;
        case CLV: v = false; break;
        case CLD: d = false; break;
        case SED: d = true; break;
        case NOP: break;
        case JMP:
            if (op.mode == ABS) target = abs;
            else { target = readWordBug(abs); nonLocal = true; }
            break;
        case JSR: push16((uint16_t)(pc + 2)); target = abs; break;
        case RTS: target = (uint16_t)(pull16() + 1); nonLocal = true; break;
        case RTI:
        {
            int r = rti();        // RTI_RESULT: the interrupt was entered by a C++ call
            if (r == RTI_RESULT) { tick(cycles); return r; }
            target = (uint16_t)r; // main program: back where the stack says
            nonLocal = true;
            break;
        }
        case BRK:
            std::fprintf(stderr, "fatal: BRK at $%04X\n", pc);
            std::exit(1);
        case BPL: branch = true; cond = !n; break;
        case BMI: branch = true; cond = n; break;
        case BVC: branch = true; cond = !v; break;
        case BVS: branch = true; cond = v; break;
        case BCC: branch = true; cond = !c; break;
        case BCS: branch = true; cond = c; break;
        case BNE: branch = true; cond = !z; break;
        case BEQ: branch = true; cond = z; break;
        case BAD: break;
        }
        if (branch && cond) { target = (uint16_t)(next + (int8_t)lo); cycles++; }

        // jmp * (or a branch to itself): nothing changes until the next event
        bool selfLoop = target == pc && !nonLocal;
        pc = target;
        entered = nonLocal;
        if (selfLoop) idle(cycles, true);
        else tick(cycles);
    }
}

// ---------------------------------------------------------------- data log
// Called before each instruction runs (recorder only): follows ROM data
// into registers and memory, and logs it where it ends up somewhere that
// says what it is (PPU, OAM, APU, mapper) or is used as an address.
void Engine::trackData(int mnemonic, int mode, uint16_t pc, uint8_t lo, uint16_t abs, uint16_t ea)
{
    Flow& f = flow;
    Mn mn = (Mn)mnemonic;
    Mode md = (Mode)mode;
    auto romKey = [&](uint16_t at) -> uint32_t { return ((uint32_t)chunkFor(at) << 16) | at; };
    // Controller reads get a source of their own (chunk $FFFF: not ROM)
    const uint32_t JOY = 0xffff0000u;
    auto srcOf = [&](uint16_t at) -> uint32_t {
        if (at >= 0x8000) return chunkFor(at) >= 0 ? romKey(at) : 0;
        if (at == 0x4016 || at == 0x4017) return JOY | at;
        // controller bits only count until they are first stored: values worked
        // out from them later (a player's speed) aren't controller variables
        uint32_t t = at < 0x2000 ? f.ram[at & 0x7ff] : at >= 0x6000 ? f.wram[at - 0x6000] : 0;
        return (t >> 16) == 0xffff ? 0 : t;
    };
    auto log = [&](uint32_t src, const char* kind, const char* detail = "") {
        if (src && (src >> 16) != 0xffff) codeLog->data((int)(src >> 16), (int)(src & 0xffff), kind, detail);
    };
    auto isRam = [](uint16_t at) { return at < 0x2000 || (at >= 0x6000 && at < 0x8000); };
    auto ramAddr = [](uint16_t at) -> uint16_t { return at < 0x2000 ? (uint16_t)(at & 0x7ff) : at; };
    auto var = [&](uint16_t at, const char* kind, const char* detail = "") { codeLog->var(ramAddr(at), kind, detail); };
    auto joyVar = [&](uint16_t at, uint32_t s) {
        if ((s >> 16) == 0xffff) { char d[8]; std::snprintf(d, sizeof d, "%04X", s & 0xffff); var(at, "joy", d); }
    };
    auto keyText = [](uint32_t k, char* buf, size_t n) {
        std::snprintf(buf, n, "%u:%04X", (unsigned)(k >> 16), (unsigned)(k & 0xffff));
    };
    // An address made of two sourced bytes: log both halves with their partner
    auto pointer = [&](uint32_t sLo, uint32_t sHi, const char* kLo, const char* kHi, uint16_t value) {
        char d[48], other[16];
        if (sLo)
        {
            if (sHi) keyText(sHi, other, sizeof other); else std::snprintf(other, sizeof other, "-");
            std::snprintf(d, sizeof d, "%s %04X", other, value);
            log(sLo, kLo, d);
        }
        if (sHi)
        {
            if (sLo) keyText(sLo, other, sizeof other); else std::snprintf(other, sizeof other, "-");
            std::snprintf(d, sizeof d, "%s %04X", other, value);
            log(sHi, kHi, d);
        }
    };
    auto taintAt = [&](uint16_t at) -> uint32_t& {
        static uint32_t none;
        none = 0;
        if (at < 0x2000) return f.ram[at & 0x7ff];
        if (at >= 0x6000 && at < 0x8000) return f.wram[at - 0x6000];
        return none;
    };
    bool memOperand = md != IMP && md != ACC && md != IMM && md != REL;

    // Data read from ROM (not an instruction fetch): who reads it
    bool reads = memOperand && ((mn >= LDA && mn <= LDY) || (mn >= ADC && mn <= BIT) || (mn >= INC && mn <= DEC) ||
                                (mn >= ASL && mn <= ROR));
    if (reads && ea >= 0x8000 && chunkFor(ea) >= 0 && chunkFor(pc) >= 0)
    {
        char d[16];
        std::snprintf(d, sizeof d, "%u:%04X", (unsigned)chunkFor(pc), pc);
        log(romKey(ea), "read", d);
    }
    // Indirect addressing: the two pointer bytes came from somewhere
    if (md == IZY || md == IZX)
    {
        uint8_t p = md == IZY ? lo : (uint8_t)(lo + registerX);
        var(p, "ptr");
        uint16_t value = (uint16_t)(readData(p) | (readData((uint8_t)(p + 1)) << 8));
        pointer(f.ram[p], f.ram[(uint8_t)(p + 1)], "ptrlo", "ptrhi", value);
    }
    uint32_t src = md == IMM ? 0 : memOperand ? srcOf(ea) : 0;
    // RAM arrays: base address and the indexes used with it
    if ((md == ABX || md == ABY || md == ZPX || md == ZPY) && (mn != JMP && mn != JSR))
    {
        uint16_t base = (md == ZPX || md == ZPY) ? lo : abs;
        if (isRam(base) && isRam(ea))
            codeLog->array(ramAddr(base), (md == ABX || md == ZPX) ? 'x' : 'y', (md == ABX || md == ZPX) ? registerX : registerY);
    }

    auto store = [&](uint32_t s, uint8_t value, uint16_t origin) {
        // A RAM variable written to a register: say which (the game's copy of it)
        if (origin != Flow::NO_RAM && !isRam(ea))
        {
            char d[16] = "";
            const char* k = nullptr;
            if (ea >= 0x2000 && ea < 0x4000)
            {
                uint16_t reg = 0x2000 | (ea & 7);
                k = "ppu";
                if (reg == 0x2005) std::snprintf(d, sizeof d, "2005%s", ppu->secondWrite() ? "y" : "x");
                else if (reg == 0x2006) std::snprintf(d, sizeof d, "2006%s", ppu->secondWrite() ? "lo" : "hi");
                else std::snprintf(d, sizeof d, "%04X", reg);
            }
            else if (ea >= 0x4000 && ea < 0x4018 && ea != 0x4014 && ea != 0x4016) { k = "apu"; std::snprintf(d, sizeof d, "%04X", ea); }
            else if (ea >= 0x8000) { k = "mapper"; std::snprintf(d, sizeof d, "%04X", ea); }
            if (k) codeLog->var(origin, k, d);
        }
        if (ea < 0x2000 || (ea >= 0x6000 && ea < 0x8000))
        {
            taintAt(ea) = s;
            joyVar(ea, s);
            if (s && ea < 0x2000 && f.oamPage >= 0 && ((ea & 0x7ff) >> 8) == f.oamPage)
            {
                char k[8];
                std::snprintf(k, sizeof k, "oam%d", ea & 3);
                char d[8];
                std::snprintf(d, sizeof d, "%02X", (ea & 0xff) >> 2);
                log(s, k, d);
            }
            return;
        }
        if (ea == 0x4014)
        {
            f.oamPage = value < 0x20 ? (value & 7) : -1;
            if (f.oamPage >= 0) var((uint16_t)(f.oamPage << 8), "oampage");
            return;
        }
        if (!s) return;
        char d[16];
        if (ea >= 0x2000 && ea < 0x4000)
        {
            uint16_t reg = 0x2000 | (ea & 7);
            if (reg == 0x2007)
            {
                uint16_t v = ppu->vramAddress() & 0x3fff;
                std::snprintf(d, sizeof d, "%04X", v);
                log(s, v < 0x2000 ? "chr" : v >= 0x3f00 ? "pal" : (v & 0x3ff) >= 0x3c0 ? "attr" : "nt", d);
            }
            else if (reg == 0x2004)
            {
                char k[8];
                std::snprintf(k, sizeof k, "oam%d", ppu->oamAddress() & 3);
                std::snprintf(d, sizeof d, "%02X", ppu->oamAddress() >> 2);
                log(s, k, d);
            }
            else { std::snprintf(d, sizeof d, "%04X", reg); log(s, "ppu", d); }
        }
        else if (ea >= 0x4000 && ea < 0x4018 && ea != 0x4014 && ea != 0x4016)
        {
            std::snprintf(d, sizeof d, "%04X", ea);
            log(s, "apu", d);
        }
        else if (ea >= 0x8000)
        {
            std::snprintf(d, sizeof d, "%04X", ea);
            log(s, "mapper", d);
        }
    };

    uint16_t origin = (memOperand && md != IND && isRam(ea)) ? ramAddr(ea) : Flow::NO_RAM;
    auto romOnly = [](uint32_t t) -> uint32_t { return (t >> 16) == 0xffff ? 0 : t; };
    uint32_t viaIndex = 0;                 // index source of the value this instruction reads
    if (memOperand && md != IND)
    {
        if (md == ABX || md == ZPX || md == IZX) viaIndex = romOnly(f.x);
        else if (md == ABY || md == ZPY || md == IZY) viaIndex = romOnly(f.y);
        if (!viaIndex && ea < 0x2000) viaIndex = f.ramIdx[ea & 0x7ff];
    }
    // A store: to RAM the index source goes with the value; to a sound
    // register, the index byte is logged as music data
    auto soundIndex = [&](uint32_t idx) {
        if (ea < 0x2000) { f.ramIdx[ea & 0x7ff] = idx; return; }
        if (idx && ea >= 0x4000 && ea < 0x4014)
        {
            char d[8];
            std::snprintf(d, sizeof d, "%04X", ea);
            log(idx, "sndidx", d);
        }
    };
    switch (mn)
    {
    case LDA: f.a = src; f.ra = origin; f.ia = viaIndex; break;
    case LDX: f.x = src; f.rx = origin; f.ix = viaIndex; break;
    case LDY: f.y = src; f.ry = origin; f.iy = viaIndex; break;
    case ADC: case SBC: case AND: case ORA: case EOR:
        if (!f.a) f.a = src;
        if (f.ra == Flow::NO_RAM) f.ra = origin;
        if (!f.ia) f.ia = viaIndex;
        if (mn == ADC || mn == SBC) f.c = f.a;
        break;
    case CLC: case SEC: case PLP: f.c = 0; break;
    case CMP: f.c = f.a; break;
    case CPX: f.c = f.x; break;
    case CPY: f.c = f.y; break;
    case ASL: case LSR: case ROL: case ROR:
    {
        uint32_t carryIn = f.c;
        bool rotate = mn == ROL || mn == ROR;
        if (md == ACC)
        {
            f.c = f.a;
            if (rotate && !f.a) f.a = carryIn;
        }
        else
        {
            uint32_t& t = taintAt(ea);
            f.c = (t >> 16) == 0xffff ? 0 : t;   // a stored controller byte doesn't pass it on
            if (rotate && !t && carryIn) { t = carryIn; joyVar(ea, carryIn); }
            // the first controller bit read (A) ends up in bit 7 with ROL, bit 0 with ROR
            if (rotate && (carryIn >> 16) == 0xffff && isRam(ea)) var(ea, "joyorder", mn == ROL ? "rol" : "ror");
        }
        break;
    }
    case INC:
        if (inNmi && isRam(ea)) var(ea, "nmiinc");     // counters the NMI steps (frame counters, timers)
        break;
    case STA: store(f.a, registerA, f.ra); soundIndex(f.ia); break;
    case STX: store(f.x, registerX, f.rx); soundIndex(f.ix); break;
    case STY: store(f.y, registerY, f.ry); soundIndex(f.iy); break;
    case TAX: f.x = f.a; f.rx = f.ra; f.ix = f.ia; break;
    case TAY: f.y = f.a; f.ry = f.ra; f.iy = f.ia; break;
    case TXA: f.a = f.x; f.ra = f.rx; f.ia = f.ix; break;
    case TYA: f.a = f.y; f.ra = f.ry; f.ia = f.iy; break;
    case TSX: f.x = 0; f.rx = Flow::NO_RAM; break;
    case PHA: f.ram[0x100 | registerS] = f.a; break;
    case PLA: f.a = f.ram[0x100 | (uint8_t)(registerS + 1)]; f.ra = Flow::NO_RAM; f.ia = 0; break;
    case PHP: f.ram[0x100 | registerS] = 0; break;
    case JSR:
        f.ram[0x100 | registerS] = 0;
        f.ram[0x100 | (uint8_t)(registerS - 1)] = 0;
        if (pc >= 0x8000 && abs >= 0x8000 && chunkFor(pc) >= 0 && chunkFor(abs) >= 0)
            codeLog->call(chunkFor(pc), pc, chunkFor(abs), abs, inIrq ? "irq" : inNmi ? "nmi" : "main");
        break;
    case RTS:
    {
        // A jump table: pushed address - 1 from ROM, then RTS
        uint8_t sl = (uint8_t)(registerS + 1), sh = (uint8_t)(registerS + 2);
        uint16_t value = (uint16_t)(ram[0x100 | sl] | (ram[0x100 | sh] << 8));
        pointer(f.ram[0x100 | sl], f.ram[0x100 | sh], "rtslo", "rtshi", value);
        f.ram[0x100 | sl] = f.ram[0x100 | sh] = 0;
        break;
    }
    case JMP:
        if (md == IND)
        {
            uint16_t hiAt = (uint16_t)((abs & 0xff00) | ((abs + 1) & 0xff));   // page-wrap bug
            uint16_t value = (uint16_t)(readData(abs) | (readData(hiAt) << 8));
            pointer(srcOf(abs), srcOf(hiAt), "jmplo", "jmphi", value);
            if (isRam(abs)) var(abs, "jmpvec");
        }
        break;
    default: break;   // INC/DEC/shifts on memory keep its source
    }
}
#endif   // NES2CPP_STANDALONE
