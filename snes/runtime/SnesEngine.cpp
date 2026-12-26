#include "SnesEngine.hpp"
#include "SnesGen.hpp"
#include "StateIO.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

// NTSC: 262 lines of 1364 master clocks (21.477 MHz), ~60.1 frames a second
static const int CLOCKS_PER_LINE = 1364;
static const int LINES_NTSC = 262;
static const int LINES_PAL = 312;

SnesEngine::SnesEngine()
    : bus(cart, ppu, apu, pad1, pad2), cpu(bus), frame(SCREEN_W * SCREEN_H, 0)
{
}

bool SnesEngine::load(const uint8_t* data, size_t size)
{
    if (!cart.loadData(data, size)) return false;
    reset();
    return true;
}

void SnesEngine::reset()
{
    ppu.reset();
    apu.reset(cart.pal());
    cart.resetChip();
    bus.reset();
    cpu.reset();
    bus.stopClock = 0;
    bus.ramChanged();
    frames = 0;
    std::fill(frame.begin(), frame.end(), 0);
}

bool SnesEngine::romCode(uint32_t addr) const
{
    uint8_t bank = addr >> 16;
    uint16_t a = addr & 0xFFFF;
    if (bank == 0x7E || bank == 0x7F) return false;
    if (cart.chip() == SNESCartridge::SDD1) {
        // ($C0-$FF: 64 KB banks; code in a bank the game moved isn't logged:
        // the converter translates the banks where the console starts them)
        if (!cart.codeAtStart(bank)) return false;
        return bank >= 0xC0 || (!(bank & 0x40) && a >= 0x8000);
    }
    if (cart.chip() == SNESCartridge::SA1) {
        // ($00-$3F/$80-$BF:$8000-$FFFF: 4 MB LoROM-style, $C0-$FF: 64 KB
        // banks; the Super MMC can move them, and code in a moved bank isn't
        // logged. I-RAM and BW-RAM code is the interpreter's.)
        if (!cart.codeAtStart(bank)) return false;
        return bank >= 0xC0 || (!(bank & 0x40) && a >= 0x8000);
    }
    if (cart.chip() == SNESCartridge::SUPERFX)   // ($40-$5F/$C0-$DF: 64 KB banks; $60-$7D, $E0-$FF aren't ROM)
        return a >= 0x8000 && (!(bank & 0x40) || !(bank & 0x20));
    if (cart.mapping() == SNESCartridge::LOROM) return a >= 0x8000;
    return bank >= 0xC0 || ((bank & 0x7F) >= 0x40 && (bank & 0x7F) < 0x7E) || a >= 0x8000;
}

// ---------------------------------------------------------------- the frame loop
//
// WarpSNES::update, as events. update() runs the CPU with
// "while (bus.clock < t) cpu.step();" before each event in turn; here the
// event runs at the first instruction boundary with bus.clock >= t, which is
// the same thing whether the instructions are interpreted or translated.

void SnesEngine::beginFrame()
{
    lines = cart.pal() ? LINES_PAL : LINES_NTSC;
    visible = ppu.overscan() ? SNESPPU::LINES_OVERSCAN : SNESPPU::LINES;
    top = (SCREEN_H - visible) / 2;   // 8 with 224 lines, 0 with 239
    lineStart = bus.clock;
    line = 0;
    frameDone = false;
    ramCovered.clear();
    startLine();
    updateStop();
}

void SnesEngine::startLine()
{
    bus.beginLine(line, lineStart);
    if (line == 0) { bus.endVBlank(); ppu.frameStart(); }
    if (line == visible + 1) { bus.startVBlank(); ppu.startVBlank(); }
    if (line == visible) bus.vblankDueAt(lineStart + CLOCKS_PER_LINE);
    if (line == visible + 4) bus.endAutoRead();

    int n = 0;
    if (line == 0) ev[n++] = { lineStart + 12, EV_HDMA_INIT };
    // the H/V timer IRQ, DRAM refresh at 536, the line drawn and HDMA at 1104,
    // in time order (update()'s insertion sort: equal times keep this order)
    Event sorted[3];
    int m = 0;
    int irqT = bus.irqTime(line);
    if (irqT >= 0) sorted[m++] = { lineStart + (uint64_t)irqT, EV_IRQ };
    sorted[m++] = { lineStart + 536, EV_REFRESH };
    sorted[m++] = { lineStart + 1104, EV_LINE };
    for (int i = 1; i < m; i++)
        for (int j = i; j > 0 && sorted[j].t < sorted[j - 1].t; j--) std::swap(sorted[j], sorted[j - 1]);
    for (int i = 0; i < m; i++) ev[n++] = sorted[i];
    ev[n++] = { lineStart + CLOCKS_PER_LINE, EV_LINE_END };
    evCount = n;
    evIndex = 0;
    nextEvent = ev[0].t;
}

void SnesEngine::runEvents()
{
    while (!frameDone && bus.clock >= nextEvent) {
        const Event e = ev[evIndex++];
        bus.syncChip();                   // (the Super FX: its IRQ; WarpSNES::update does the same)
        switch (e.kind) {
        case EV_HDMA_INIT: bus.hdmaInit(); break;
        case EV_IRQ: bus.raiseTimerIRQ(); break;
        case EV_REFRESH: bus.idleClocks(40); break;
        case EV_LINE:
            if (line >= 1 && line <= visible && top + line - 1 < SCREEN_H)
                ppu.renderLine(line, &frame[(top + line - 1) * SCREEN_W]);
            if (line <= visible) bus.hdmaRun();
            break;
        case EV_LINE_END:
            lineStart += CLOCKS_PER_LINE;
            if (++line < lines) startLine();
            else {
                apu.endFrame(bus.clock);
                frames++;
                frameDone = true;
            }
            continue;
        }
        nextEvent = ev[evIndex].t;
    }
    if (frameDone) nextEvent = 0;
}

void SnesEngine::updateStop()
{
    bus.stopClock = (frameDone || interruptWaiting() || cpu.wai || cpu.stp || bus.ramLeave) ? 0 : nextEvent;
}

bool SnesEngine::service()
{
    if (bus.clock >= nextEvent) runEvents();
    updateStop();
    return bus.stopClock == 0;
}

void SnesEngine::logCode()
{
    CPU65816::Regs& r = cpu.r;
    uint32_t addr = ((uint32_t)r.PB << 16) | r.PC;
    if (romCode(addr)) {
        if (codeRecord.insert((addr << 3) | s2c::stateOf(r)).second) codeRecordChanged = true;
    } else if (isRamAddress(addr) && !ramCovered.count(((uint32_t)r.PB << 19) | s2c::keyOf(r)))
        logRamEntry(addr, (int)s2c::stateOf(r));
}

void SnesEngine::interpretStep()
{
    CPU65816::Regs& r = cpu.r;
    uint32_t addr = ((uint32_t)r.PB << 16) | r.PC;
    if (!romCode(addr)) ramSteps++;
    logCode();
    interpretedSteps++;
    cpu.step();
}

void SnesEngine::runFrame()
{
    if (!cart.loaded() || stopped()) return;
    CPU65816::Regs& r = cpu.r;
    beginFrame();
    for (;;) {
        if (bus.clock >= bus.stopClock) {
            if (bus.clock >= nextEvent) runEvents();
            if (frameDone) break;
            updateStop();
        }
        if (cpu.stp || cpu.wai || bus.nmiPending || bus.irqLine) {
            if (cpu.stp || (cpu.wai && !bus.nmiPending && !bus.irqLine)) {
                // Nothing to do until something happens: the CPU's idle
                // cycles (6 clocks each) up to the next event at once
                if (bus.clock < nextEvent) bus.clock += (nextEvent - bus.clock + 5) / 6 * 6;
                continue;
            }
            if (bus.nmiPending || !(r.P & CPU65816::FI)) {
                cpu.step();       // an interrupt's entry: the interpreter's own
                continue;
            }
            // An IRQ while I is set: nothing happens, the code carries on (and
            // WAI ends: what CPU65816::step does, before it runs the next
            // instruction, which is the translation's to run)
            cpu.wai = false;
        }
        if (native) {
            BankFn f = native[r.PB];
            if (f && cart.codeAtStart(r.PB) && f(*this, s2c::keyOf(r))) {
                nativeEntries++;
                continue;
            }
            if (ramNative && ramNative->insnCount && runRam()) continue;
        }
        if (noInterpreter) {
            // (a standalone build: the code is logged, and the game stops here)
            logCode();
            static const char* const names[5] = { "mx", "mX", "Mx", "MX", "E" };
            char where[96];
            snprintf(where, sizeof where, "$%02X:%04X (%s)%s", r.PB, r.PC, names[s2c::stateOf(r)],
                     romCode(((uint32_t)r.PB << 16) | r.PC) ? "" : ", in RAM");
            stopReason = std::string("The game reached code that wasn't translated, at ") + where +
                         ". This build has no interpreter (standalone), so it stopped there.";
            if (cart.missingAt >= 0)
                stopReason += " It had read ROM data this build doesn't have, too.";
            return;
        }
        interpretStep();
    }
    if (cart.missingAt >= 0) {
        // (a standalone build read ROM data it doesn't have: logged, and the
        // frame finished so it logs what the rest of the frame reads too)
        char where[160];
        snprintf(where, sizeof where, "%lu byte(s) of it, the first at ROM offset $%06X",
                 (unsigned long)cart.missingCount, (unsigned)cart.missingAt);
        stopReason = std::string("The game read ROM data this build doesn't have (") + where +
                     "). This build is standalone: it has only the ROM data that earlier sessions "
                     "read, so it stopped there.";
    }
}

// ---------------------------------------------------------------- save states
// (WarpSNES's format, version 3: the same bytes it saves between frames)

static const char STATE_MAGIC[4] = { 'W', 'S', 'N', 'S' };
static const uint32_t STATE_VERSION = 3;

static bool serializeAll(StateIO& s, CPU65816& cpu, SNESBus& bus, SNESPPU& ppu, SNESAPU& apu,
                         SNESPad& pad1, SNESPad& pad2, SNESCartridge& cart, uint64_t& frames)
{
    char magic[4];
    uint32_t version = STATE_VERSION;
    memcpy(magic, STATE_MAGIC, 4);
    s.bytes(magic, 4);
    s.pod(version);
    if (s.loading() && (memcmp(magic, STATE_MAGIC, 4) != 0 || version != STATE_VERSION)) return false;
    cpu.serialize(s);
    bus.serialize(s);
    ppu.serialize(s);
    apu.serialize(s);
    pad1.serialize(s);
    pad2.serialize(s);
    cart.serialize(s);
    s.pod(frames);
    return s.ok();
}

bool SnesEngine::saveState(std::vector<uint8_t>& out)
{
    if (!cart.loaded()) return false;
    std::ostringstream o(std::ios::binary);
    StateIO s(o);
    if (!serializeAll(s, cpu, bus, ppu, apu, pad1, pad2, cart, frames)) return false;
    const std::string& d = o.str();
    out.assign(d.begin(), d.end());
    return true;
}

bool SnesEngine::loadState(const std::vector<uint8_t>& in)
{
    if (!cart.loaded()) return false;
    std::vector<uint8_t> before;
    saveState(before);
    std::istringstream i(std::string(in.begin(), in.end()), std::ios::binary);
    StateIO s(i);
    if (!serializeAll(s, cpu, bus, ppu, apu, pad1, pad2, cart, frames)) {
        std::istringstream b(std::string(before.begin(), before.end()), std::ios::binary);
        StateIO sb(b);
        serializeAll(sb, cpu, bus, ppu, apu, pad1, pad2, cart, frames);   // put things back
        return false;
    }
    bus.stopClock = 0;
    bus.ramChanged();
    return true;
}
