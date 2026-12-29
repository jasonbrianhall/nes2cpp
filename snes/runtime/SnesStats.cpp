#include "SnesStats.hpp"
#include <cstdarg>
#include <cstdio>
#include <cstring>

#ifndef SNES_NO_STATS

#ifdef __DJGPP__
#include <time.h>
#else
#include <chrono>
#include <thread>
#endif

namespace SnesStats {

bool on = false;
uint32_t counts[COUNTS];

static uint32_t frames;
static uint64_t countsDone[COUNTS];   // (counts[] at the last report)

#ifdef __DJGPP__
// ---------------------------------------------------------------- MS-DOS: the clock at each change
int current = FRONT;
static uint64_t (*clockNow)() = nullptr;
static uint64_t clockHz = UCLOCKS_PER_SEC;
static uint64_t mark;                 // when current started
static uint64_t ticks[PARTS];
static uint64_t periodStart;

static uint64_t now()
{
    if (clockNow) return clockNow();
    static uint64_t last;             // (uclock can step back across a tick)
    uint64_t t = (uint64_t)uclock();
    if (t < last) return last;
    return last = t;
}

void setClock(uint64_t (*fn)(), uint64_t hz)
{
    clockNow = fn;
    clockHz = hz ? hz : 1;
}

void changePart(int p)
{
    uint64_t t = now();
    ticks[current] += t - mark;
    mark = t;
    current = p;
}

static void startClock()
{
    memset(ticks, 0, sizeof ticks);
    current = FRONT;
    mark = periodStart = now();
}

static void stopClock() {}

static void takeTimes(double* ms, double& seconds)
{
    changePart(current);              // (the time so far to the part running)
    uint64_t t = mark;
    for (int p = 0; p < PARTS; p++) { ms[p] = ticks[p] * 1000.0 / clockHz; ticks[p] = 0; }
    seconds = (double)(t - periodStart) / clockHz;
    periodStart = t;
}

#else
// ---------------------------------------------------------------- desktop: a thread looks
std::atomic<int> current(FRONT);
static std::atomic<bool> sampling(false);
static std::atomic<uint64_t> nanos[PARTS];
static std::thread sampler;
static uint64_t nanosDone[PARTS];
static std::chrono::steady_clock::time_point periodStart;

void setClock(uint64_t (*)(), uint64_t) {}

static void sample()
{
    using namespace std::chrono;
    steady_clock::time_point last = steady_clock::now();
    uint32_t jitter = 12345;
    while (sampling.load(std::memory_order_relaxed)) {
        // About 30 us apart, not quite evenly (so it doesn't fall into step
        // with something the emulator does at a steady rate)
        jitter = jitter * 1103515245u + 12345u;
        std::this_thread::sleep_for(microseconds(20 + ((jitter >> 16) % 20)));
        steady_clock::time_point t = steady_clock::now();
        int p = current.load(std::memory_order_relaxed);
        if (p >= 0 && p < PARTS)
            nanos[p].fetch_add((uint64_t)duration_cast<nanoseconds>(t - last).count(), std::memory_order_relaxed);
        last = t;
    }
}

static void startClock()
{
    for (int p = 0; p < PARTS; p++) nanosDone[p] = nanos[p].load();
    current.store(FRONT);
    periodStart = std::chrono::steady_clock::now();
    sampling.store(true);
    sampler = std::thread(sample);
}

static void stopClock()
{
    sampling.store(false);
    if (sampler.joinable()) sampler.join();
}

// (the thread stopped before the program ends, on or not)
static struct StopAtExit { ~StopAtExit() { sampling.store(false); if (sampler.joinable()) sampler.join(); } } stopAtExit;

static void takeTimes(double* ms, double& seconds)
{
    using namespace std::chrono;
    for (int p = 0; p < PARTS; p++) {
        uint64_t n = nanos[p].load(std::memory_order_relaxed);
        ms[p] = (n - nanosDone[p]) / 1e6;
        nanosDone[p] = n;
    }
    steady_clock::time_point t = steady_clock::now();
    seconds = duration_cast<duration<double>>(t - periodStart).count();
    periodStart = t;
}
#endif

// ---------------------------------------------------------------- both

void enable(bool enabled)
{
    if (enabled == on) return;
    if (enabled) {
        frames = 0;
        for (int c = 0; c < COUNTS; c++) countsDone[c] = counts[c] = 0;
        startClock();
        on = true;
    } else {
        on = false;
        stopClock();
    }
}

void frameDone()
{
    if (on) frames++;
}

Report report()
{
    Report r;
    if (!on) return r;
    takeTimes(r.ms, r.seconds);
    r.frames = frames;
    frames = 0;
    for (int c = 0; c < COUNTS; c++) {
        r.counts[c] = counts[c] - countsDone[c];
        countsDone[c] = counts[c];
    }
    return r;
}

} // namespace SnesStats

#else // SNES_NO_STATS

namespace SnesStats {
void enable(bool) {}
void setClock(uint64_t (*)(), uint64_t) {}
void frameDone() {}
Report report() { return Report(); }
}

#endif

namespace SnesStats {

const char* partName(int p)
{
    static const char* const names[PARTS] = {
        "Idle", "Front end", "CPU", "CPU (translated)", "DMA/HDMA",
        "PPU backgrounds", "PPU mode 7", "PPU sprites", "PPU windows", "PPU mixing",
        "SPC700", "Sound DSP", "Cartridge chip",
    };
    return p >= 0 && p < PARTS ? names[p] : "?";
}

double Report::emulation() const
{
    double t = 0;
    for (int p = CPU; p < PARTS; p++) t += perFrame(p);
    return t;
}

#ifdef __GNUC__
static std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
#endif
static std::string fmt(const char* f, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof buf, f, ap);
    va_end(ap);
    return buf;
}

std::vector<std::string> screenLines(const Report& r, double fps)
{
    std::vector<std::string> out;
    if (!r.frames || r.seconds <= 0) { out.push_back("Measuring..."); return out; }
    double emu = r.emulation();
    double budget = fps > 0 ? 1000.0 / fps : 16.7;
    // (ms with two decimals while a frame takes under 10 ms, as on a fast PC)
    const char* num = emu < 10 ? "%-12s%5.2f %3.0f%%" : "%-12s%5.1f %3.0f%%";
    out.push_back(fmt(emu < 10 ? "%.0f fps  %.2f of %.1f ms" : "%.0f fps  %.1f of %.1f ms",
                      r.frames / r.seconds, emu, budget));
    // A part's line; the small ones (under 1%) left out unless always shown
    auto row = [&](const char* name, double ms, bool always) {
        double pct = emu > 0 ? ms * 100 / emu : 0;
        if (!always && pct < 1) return;
        out.push_back(fmt(num, name, ms, pct));
    };
    row("CPU", r.perFrame(CPU) + r.perFrame(CPU_NATIVE), true);
    if (r.ms[CPU_NATIVE] > 0 && r.ms[CPU] > 0) {
        row(" translated", r.perFrame(CPU_NATIVE), false);
        row(" interpreted", r.perFrame(CPU), false);
    }
    row("DMA/HDMA", r.perFrame(DMA), false);
    double ppu = 0;
    for (int p = PPU_BG; p <= PPU_MIX; p++) ppu += r.perFrame(p);
    row("PPU", ppu, true);
    row(" backgrounds", r.perFrame(PPU_BG), false);
    row(" mode 7", r.perFrame(PPU_MODE7), false);
    row(" sprites", r.perFrame(PPU_OBJ), false);
    row(" windows", r.perFrame(PPU_WINDOW), false);
    row(" mixing", r.perFrame(PPU_MIX), false);
    row("SPC700", r.perFrame(APU_SPC), false);
    row("Sound DSP", r.perFrame(APU_DSP), false);
    row("Cart chip", r.perFrame(CHIP), false);
    // (the front end: the picture to the screen, menus, rewind; not in the
    // total above, which is the emulator's)
    out.push_back(fmt(emu < 10 ? "%-12s%5.2f" : "%-12s%5.1f", "Front end", r.perFrame(FRONT)));
    double f = r.frames;
    uint64_t bg = r.counts[BG_DRAWN] + r.counts[BG_KEPT];
    out.push_back(fmt("Mid-line %.0f  BG kept %.0f%%", r.counts[SEGMENTS] / f, bg ? r.counts[BG_KEPT] * 100.0 / bg : 0.0));
    return out;
}

std::string logLine(const Report& r)
{
    std::string s = fmt("%.2fs %u frames", r.seconds, r.frames);
    for (int p = 0; p < PARTS; p++)
        if (r.ms[p] > 0) s += fmt("; %s %.2f ms/frame", partName(p), r.perFrame(p));
    double f = r.frames ? r.frames : 1;
    s += fmt("; lines %.0f, mid-line %.0f, BG drawn %.0f, BG kept %.0f",
             r.counts[LINES] / f, r.counts[SEGMENTS] / f, r.counts[BG_DRAWN] / f, r.counts[BG_KEPT] / f);
    return s;
}

} // namespace SnesStats
