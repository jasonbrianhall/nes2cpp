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
        char line[128], kind;
        int chunk;
        unsigned address;
        while (std::fgets(line, sizeof(line), f))
            if (std::sscanf(line, "%c %d %x", &kind, &chunk, &address) == 3)
                (kind == 'E' ? entries : code).insert(key(chunk, (int)address));
        std::fclose(f);
    }
    loaded = code.size();
    static bool registered = false;
    if (!registered) { std::atexit(saveActiveLog); registered = true; }
    activeLog = this;
}

CodeLog::~CodeLog()
{
    save();
    if (activeLog == this) activeLog = nullptr;
}

void CodeLog::ram(int address)
{
    if (ramCode.insert(address).second && verbose)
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
    std::fprintf(f, "# nes2cpp code record: C = instruction, E = entry point (chunk, address)\n");
    for (uint32_t k : code) std::fprintf(f, "C %u %04X\n", (unsigned)(k >> 16), (unsigned)(k & 0xffff));
    for (uint32_t k : entries) std::fprintf(f, "E %u %04X\n", (unsigned)(k >> 16), (unsigned)(k & 0xffff));
    bool ok = std::fclose(f) == 0;
    if (ok)
    {
        std::remove(path.c_str());
        ok = std::rename(tmp.c_str(), path.c_str()) == 0;
    }
    if (!ok) { std::remove(tmp.c_str()); std::fprintf(stderr, "cannot write %s\n", path.c_str()); return false; }
    changed = false;
    addedCount = code.size() - loaded;
    if (verbose)
        std::fprintf(stderr, "recorder: %zu instructions, %zu entry points in %s\n",
                     code.size(), entries.size(), path.c_str());
    return true;
}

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

// ---------------------------------------------------------------- interpreter
bool Engine::hasNative(int chunkIndex, int pc) const
{
    if (!native || chunkIndex < 0 || chunkIndex >= native->chunks || !native->table[chunkIndex]) return false;
    const uint16_t* begin = native->table[chunkIndex];
    const uint16_t* end = begin + native->count[chunkIndex];
    return std::binary_search(begin, end, (uint16_t)pc);
}

int Engine::interpret(int startPc)
{
    static bool initialised = false;
    if (!initialised) { initOps(); initialised = true; }

    uint16_t pc = (uint16_t)startPc;
    bool entered = true;          // reached by a non-local transfer
    int fromChunk = -2;

    for (;;)
    {
        if (inNmi && interruptLeft()) continueAsMain(pc);   // NMI returned past its frame
        if (jumpCheck) checkpoint(pc);   // save state, NMI that left, precise NMI
        int chunkIndex = pc >= 0x8000 ? chunkFor(pc) : -1;
        if (chunkIndex >= 0 && native && hasNative(chunkIndex, pc))
            return pc;            // back to the translated code
        if (codeLog)
        {
            if (chunkIndex < 0) codeLog->ram(pc);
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
