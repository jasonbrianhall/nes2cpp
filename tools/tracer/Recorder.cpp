// nes2cpp code recorder (build tool, not part of converted games).
//
// Stands in for the generated Game.cpp: it interprets the ROM's 6502 code on
// the normal runtime (same PPU/APU/memory map/mapper) and records every
// (PRG chunk, address) that runs as an instruction, plus every place that is
// entered by something other than falling through or a direct jump/branch
// within the same chunk (RTS, RTI, JMP (ind), vectors, cross-bank calls).
// converter/banked.py uses that record to know where the code is and which
// bank a call into the switchable window lands in.
//
// The record is merged into the file named by NES2CPP_TRACE (so several play
// sessions add up) when the program exits. Save states (F5-F8, Ctrl+F5-F8)
// work here too, so one session can go back and take another path; they're
// kept apart from the game's own (<game>-trace1.sav ...).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "Engine.hpp"

namespace
{
enum Mode { IMP, ACC, IMM, ZP, ZPX, ZPY, REL, ABS, ABX, ABY, IND, IZX, IZY };

struct RawOp { const char* name; const char* mode; int cycles; };
const RawOp rawOps[256] = {
#include "opcodes.inc"
};

struct Op { std::string name; Mode mode; int cycles; bool valid; };
Op ops[256];

void initOps()
{
    static const std::map<std::string, Mode> modes = {
        {"imp", IMP}, {"acc", ACC}, {"imm", IMM}, {"zp", ZP}, {"zpx", ZPX}, {"zpy", ZPY},
        {"rel", REL}, {"abs", ABS}, {"abx", ABX}, {"aby", ABY}, {"ind", IND}, {"izx", IZX}, {"izy", IZY}};
    for (int k = 0; k < 256; k++)
    {
        ops[k].valid = rawOps[k].name != nullptr;
        if (!ops[k].valid) continue;
        ops[k].name = rawOps[k].name;
        ops[k].mode = modes.at(rawOps[k].mode);
        ops[k].cycles = rawOps[k].cycles;
    }
}

typedef std::pair<int, int> Loc;   // (chunk, address)

struct Record
{
    std::set<Loc> code, entries;
    std::set<int> ramCode;
    std::string path;

    Record()
    {
        const char* p = std::getenv("NES2CPP_TRACE");
        path = p ? p : "game.trace";
        FILE* f = std::fopen(path.c_str(), "r");
        if (!f) return;
        char kind;
        int chunk;
        unsigned addr;
        char line[128];
        while (std::fgets(line, sizeof(line), f))
            if (std::sscanf(line, "%c %d %x", &kind, &chunk, &addr) == 3)
                (kind == 'E' ? entries : code).insert(Loc(chunk, (int)addr));
        std::fclose(f);
    }

    ~Record() { save(); }

    void save()
    {
        FILE* f = std::fopen(path.c_str(), "w");
        if (!f) { std::fprintf(stderr, "recorder: cannot write %s\n", path.c_str()); return; }
        std::fprintf(f, "# nes2cpp code record: C = instruction, E = entry point (chunk, address)\n");
        for (const Loc& l : code) std::fprintf(f, "C %d %04X\n", l.first, l.second);
        for (const Loc& l : entries) std::fprintf(f, "E %d %04X\n", l.first, l.second);
        std::fclose(f);
        std::fprintf(stderr, "recorder: %zu instructions, %zu entry points in %s\n",
                     code.size(), entries.size(), path.c_str());
    }
};

Record& record()
{
    static Record r;
    return r;
}
} // namespace

void Engine::loadConstantData() {}

int Engine::runChunk(int, int pc) { return pc; }   // unused by the recorder

void Engine::code(int mode)
{
    static bool initialised = false;
    if (!initialised) { initOps(); initialised = true; }
    Record& rec = record();
    interruptUsesStack = true;
    resumable = true;         // save states: any instruction is a safe point here

    uint16_t pc = mode == 2 ? (uint16_t)resumePc : readWord(mode == 0 ? 0xfffc : 0xfffa);
    bool entered = true;      // pc was reached by a non-local transfer
    int fromChunk = -1;

    for (;;)
    {
        if (mode == 1 && interruptLeft()) continueAsMain(pc);   // NMI returned past its frame
        if (suspend) checkpoint(pc);
        int chunkIndex = pc >= 0x8000 ? chunkFor(pc) : -1;
        if (chunkIndex < 0)
        {
            if (rec.ramCode.insert(pc).second)
                std::fprintf(stderr, "recorder: code runs from RAM at $%04X; this can't be "
                                     "translated statically\n", pc);
        }
        else
        {
            rec.code.insert(Loc(chunkIndex, pc));
            if (entered || (fromChunk >= 0 && fromChunk != chunkIndex))
                rec.entries.insert(Loc(chunkIndex, pc));
        }
        entered = false;
        fromChunk = chunkIndex;

        uint8_t opcode = readData(pc);
        const Op& op = ops[opcode];
        if (!op.valid)
        {
            std::fprintf(stderr, "recorder: undocumented opcode $%02X at $%04X (chunk %d); stopping\n",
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
        const std::string& mn = op.name;
        int cycles = op.cycles;
        uint16_t target = next;
        bool nonLocal = false;     // RTS / RTI / JMP (ind)

        if (mn == "lda") a = operand();
        else if (mn == "ldx") x = operand();
        else if (mn == "ldy") y = operand();
        else if (mn == "sta") writeData(ea, registerA);
        else if (mn == "stx") writeData(ea, registerX);
        else if (mn == "sty") writeData(ea, registerY);
        else if (mn == "adc") a += operand();
        else if (mn == "sbc") a -= operand();
        else if (mn == "and") a &= operand();
        else if (mn == "ora") a |= operand();
        else if (mn == "eor") a ^= operand();
        else if (mn == "cmp") compare(registerA, operand());
        else if (mn == "cpx") compare(registerX, operand());
        else if (mn == "cpy") compare(registerY, operand());
        else if (mn == "bit") bit(operand());
        else if (mn == "inc") incMem(ea);
        else if (mn == "dec") decMem(ea);
        else if (mn == "inx") ++x;
        else if (mn == "iny") ++y;
        else if (mn == "dex") --x;
        else if (mn == "dey") --y;
        else if (mn == "asl") { if (op.mode == ACC) a <<= 1; else aslMem(ea); }
        else if (mn == "lsr") { if (op.mode == ACC) a >>= 1; else lsrMem(ea); }
        else if (mn == "rol") { if (op.mode == ACC) a.rol(); else rolMem(ea); }
        else if (mn == "ror") { if (op.mode == ACC) a.ror(); else rorMem(ea); }
        else if (mn == "tax") x = registerA;
        else if (mn == "tay") y = registerA;
        else if (mn == "txa") a = registerX;
        else if (mn == "tya") a = registerY;
        else if (mn == "tsx") x = registerS;
        else if (mn == "txs") registerS = registerX;
        else if (mn == "pha") push(registerA);
        else if (mn == "pla") a = pull();
        else if (mn == "php") push(getP());
        else if (mn == "plp") setP(pull());
        else if (mn == "clc") c = false;
        else if (mn == "sec") c = true;
        else if (mn == "cli") i = false;
        else if (mn == "sei") i = true;
        else if (mn == "clv") v = false;
        else if (mn == "cld") d = false;
        else if (mn == "sed") d = true;
        else if (mn == "nop") {}
        else if (mn == "jmp")
        {
            if (op.mode == ABS) target = abs;
            else { target = readWordBug(abs); nonLocal = true; }
        }
        else if (mn == "jsr") { push16((uint16_t)(pc + 2)); target = abs; }
        else if (mn == "rts") { target = (uint16_t)(pull16() + 1); nonLocal = true; }
        else if (mn == "rti")
        {
            setP(pull());
            pull16();
            tick(cycles);
            return;           // the interrupt was entered by a C++ call
        }
        else if (mn == "brk")
        {
            std::fprintf(stderr, "recorder: BRK at $%04X; stopping\n", pc);
            std::exit(1);
        }
        else
        {
            bool cond = false;
            if (mn == "bpl") cond = !n;
            else if (mn == "bmi") cond = n;
            else if (mn == "bvc") cond = !v;
            else if (mn == "bvs") cond = v;
            else if (mn == "bcc") cond = !c;
            else if (mn == "bcs") cond = c;
            else if (mn == "bne") cond = !z;
            else if (mn == "beq") cond = z;
            if (cond) { target = (uint16_t)(next + (int8_t)lo); cycles++; }
        }

        pc = target;
        entered = nonLocal;
        tick(cycles);
    }
}
