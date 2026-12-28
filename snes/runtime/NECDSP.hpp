#ifndef SNES_NECDSP_HPP
#define SNES_NECDSP_HPP

/*
 * NEC's DSP chips run at the level of their own program: the uPD77C25 on
 * the DSP-2 (Dungeon Master), DSP-3 (SD Gundam GX) and DSP-4 (Top Gear
 * 3000) boards, and the uPD96050 on Seta's ST010 (F1 ROC II) and ST011
 * (Hayazashi Nidan Morita Shougi).
 *
 * Their programs (the "firmware") are in the chip, not in the game's ROM,
 * and aren't included here: put the dump next to the game (dsp2.rom,
 * dsp3.rom, dsp4.rom, st010.rom or st011.rom: the program, 3 bytes an
 * instruction, then the data ROM, 2 bytes a word, both low byte first; or
 * the two halves as dsp2.program.rom and dsp2.data.rom and so on).
 * Without it the chip does nothing and the game won't get far.
 *
 * The SNES side: a data register (DR, 8 or 16 bits) and a status register
 * (SR, bit 7 = RQM: the chip wants the next byte or has one), plus, on
 * the uPD96050, its data RAM (4 KB, the game's battery RAM on Seta's
 * boards). The chip runs alongside the console, an instruction a cycle,
 * caught up to the console's clock before each access (run()).
 */

#include <cstdint>
#include <vector>
#include "StateIO.hpp"

class SNESNECDSP
{
public:
    enum Model { UPD7725, UPD96050 };

    // model, the program and data ROM (the dump as above; false: it's the
    // wrong size), and the clock it runs at (Hz)
    bool load(Model m, const std::vector<uint8_t>& firmware, uint32_t hz);
    // The uPD96050's data RAM lives in the cartridge's battery RAM (4 KB,
    // words low byte first); the uPD77C25's (512 bytes) is the chip's own
    void connectRAM(std::vector<uint8_t>* battery) { ramv = battery; }
    void unload() { loaded = false; }
    bool hasProgram() const { return loaded; }
    void reset();
    void syncClock(uint64_t clock) { last = clock; frac = 0; }
    void run(uint64_t clock);             // up to the console's clock (master clocks)

    uint8_t readSR() const { return (uint8_t)(status() >> 8); }
    uint8_t readDR();
    void writeDR(uint8_t v);
    // uPD96050: its data RAM, a byte at a time (low byte of word 0 first)
    uint8_t readDP(uint16_t a);
    void writeDP(uint16_t a, uint8_t v);

    void serialize(StateIO& s);

    // One instruction (tools/necdsptest checks it against another core)
    void step();
    // What the test sees
    struct Regs {
        uint16_t pc, rp, dp, sp, stack[16];
        uint16_t si, so, tr, trb, dr, sr;
        int16_t k, l, m, n, a, b;
        uint8_t fa, fb;                   // flags: ov0 ov1 z c s0 s1 (bits 0-5)
        uint8_t drs;                      // DR byte state
    };
    Regs regs() const;
    void setRegs(const Regs& r);
    uint32_t program[16384];
    uint16_t dataROM[2048];
    std::vector<uint8_t>& dataRAM() { return ramv && model == UPD96050 ? *ramv : own; }
    uint16_t ramWord(uint16_t i) { std::vector<uint8_t>& m = dataRAM(); return (uint16_t)(m[i * 2] | (m[i * 2 + 1] << 8)); }
    void setRamWord(uint16_t i, uint16_t v) { std::vector<uint8_t>& m = dataRAM(); m[i * 2] = (uint8_t)v; m[i * 2 + 1] = (uint8_t)(v >> 8); }

private:
    Model model = UPD7725;
    bool loaded = false;
    uint32_t hz = 7600000;
    uint64_t last = 0, frac = 0;
    uint16_t pcMask = 0x7FF, rpMask = 0x3FF, dpMask = 0xFF;
    std::vector<uint8_t>* ramv = nullptr;
    std::vector<uint8_t> own = std::vector<uint8_t>(4096, 0);

    struct Flags { bool ov0, ov1, z, c, s0, s1; };
    struct State {
        uint16_t pc, rp, dp;
        uint8_t sp;
        uint16_t stack[16];
        uint16_t si, so, tr, trb, dr;
        int16_t k, l, m, n, a, b;
        Flags fa, fb;
        // status register
        bool p0, p1, ei, sic, soc, drc, dma, drs, usf0, usf1, rqm;
    } r;

    uint16_t status() const;
    void setStatus(uint16_t v);
    static uint8_t packFlags(const Flags& f);
    static Flags unpackFlags(uint8_t v);
    void execOP(uint32_t op);
    void execJP(uint32_t op);
    void execLD(uint32_t op);
};

#endif
