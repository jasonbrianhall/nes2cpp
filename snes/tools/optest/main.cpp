// snes/tools/optest: each case runs one instruction on the interpreter and
// as translated, from the same state, and compares what they did.
#include <cstdio>
#include "Harness.hpp"

static void setup(SnesEngine& e, const Case& c)
{
    e.cpu.reset();   // (clears WAI/STP)
    e.bus.mem.clear(); e.bus.log.clear();
    e.bus.clock = 1000; e.bus.memsel = (uint8_t)c.memsel; e.bus.seed = c.seed; e.bus.mdr = 0;
    uint32_t at = (uint32_t)c.bank << 16 | c.pc;
    e.bus.mem[at] = c.op;
    for (int i = 0; i < c.count; i++) e.bus.mem[(at & 0xFF0000) | ((at + 1 + i) & 0xFFFF)] = c.operands[i];
    e.bus.codeStart = at; e.bus.codeLength = 1 + c.count;
    if (c.op == 0x42) e.bus.codeLength = 1;          // WDM's second byte isn't read at all
    CPU65816::Regs& r = e.cpu.regsMutable();
    r.A = c.A; r.X = c.X; r.Y = c.Y; r.S = c.S; r.D = c.D; r.DB = c.DB; r.PB = c.bank; r.PC = c.pc;
    r.E = c.state == 4;
    r.P = c.P;
    if (r.E) { r.P |= 0x30; r.S = 0x0100 | (r.S & 0xFF); }
    else { r.P = (r.P & ~0x30) | ((c.state & 2) ? 0x20 : 0) | ((c.state & 1) ? 0x10 : 0); }
    if (r.E || (r.P & 0x10)) { r.X &= 0xFF; r.Y &= 0xFF; }
    e.bus.nmiPending = e.bus.irqLine = false;
}

int main()
{
    int fails = 0, shown = 0;
    static SnesEngine a, b;
    for (int i = 0; i < kCaseCount; i++) {
        const Case& c = kCases[i];
        setup(a, c); a.cpu.step();
        setup(b, c); c.fn(b);
        const CPU65816::Regs &ra = a.cpu.regsMutable(), &rb = b.cpu.regsMutable();
        bool ok = ra.A == rb.A && ra.X == rb.X && ra.Y == rb.Y && ra.S == rb.S && ra.D == rb.D &&
                  ra.PC == rb.PC && ra.DB == rb.DB && ra.PB == rb.PB && ra.P == rb.P && ra.E == rb.E &&
                  a.waiting() == b.waiting() && a.stopped() == b.stopped() && a.bus.clock == b.bus.clock &&
                  a.bus.mdr == b.bus.mdr && a.bus.log.size() == b.bus.log.size();
        for (size_t k = 0; ok && k < a.bus.log.size(); k++) {
            const auto &x = a.bus.log[k], &y = b.bus.log[k];
            ok = x.clock == y.clock && x.addr == y.addr && x.value == y.value && x.write == y.write;
        }
        if (!ok) {
            fails++;
            if (shown++ < 20) {
                printf("FAIL case %d: op %02X state %d at %02X:%04X\n", i, c.op, c.state, c.bank, c.pc);
                printf("  interp: A%04X X%04X Y%04X S%04X D%04X PC%02X:%04X DB%02X P%02X E%d clk %llu mdr %02X acc %zu\n",
                       ra.A, ra.X, ra.Y, ra.S, ra.D, ra.PB, ra.PC, ra.DB, ra.P, ra.E,
                       (unsigned long long)a.bus.clock, a.bus.mdr, a.bus.log.size());
                printf("  transl: A%04X X%04X Y%04X S%04X D%04X PC%02X:%04X DB%02X P%02X E%d clk %llu mdr %02X acc %zu\n",
                       rb.A, rb.X, rb.Y, rb.S, rb.D, rb.PB, rb.PC, rb.DB, rb.P, rb.E,
                       (unsigned long long)b.bus.clock, b.bus.mdr, b.bus.log.size());
                for (size_t k = 0; k < a.bus.log.size() || k < b.bus.log.size(); k++) {
                    if (k < a.bus.log.size()) printf("    i %llu %06X %02X %c", (unsigned long long)a.bus.log[k].clock, a.bus.log[k].addr, a.bus.log[k].value, a.bus.log[k].write ? 'w' : 'r');
                    else printf("                        ");
                    if (k < b.bus.log.size()) printf("   t %llu %06X %02X %c", (unsigned long long)b.bus.log[k].clock, b.bus.log[k].addr, b.bus.log[k].value, b.bus.log[k].write ? 'w' : 'r');
                    printf("\n");
                }
            }
        }
    }
    printf("%d cases, %d failed\n", kCaseCount, fails);
    return fails ? 1 : 0;
}
