#ifndef SNES_STATS_HPP
#define SNES_STATS_HPP

/*
 * Where the time goes: how much of each frame the game's code, the PPU's
 * parts, the sound chips and a cartridge chip take. Off unless turned on
 * (F10, or Help > Statistics, each time the program runs); off, all it
 * costs is a test of a flag where a part starts.
 *
 * The code marks what it's doing: a Scope at the start of each part says
 * "this part from here to the end of the block" (they nest: the CPU's code
 * writing a PPU register that draws part of a line is PPU time while it
 * draws). The time is then put to the part that was running:
 *
 *  - desktop builds: a second thread looks at the part running now about
 *    every 30 microseconds and gives it the time since it last looked, so
 *    marking a part costs two stores and the game runs as fast as without;
 *  - MS-DOS (no threads, and under vmdos no timer interrupt either): each
 *    change of part reads the clock (setClock: the TSC where the CPU has
 *    one, as SDL's own clock), which costs a little more.
 *
 * report() gives the numbers since the last one: milliseconds per frame for
 * each part, and a few counts (lines drawn, mid-line redraws, background
 * lines kept from an earlier frame).
 *
 * A build with SNES_NO_STATS defined has none of it (on is always false).
 */

#include <cstdint>
#include <string>
#include <vector>
#ifndef __DJGPP__
#include <atomic>
#endif

namespace SnesStats {

enum Part {
    IDLE,          // the front end waiting (the next frame's time, vsync)
    FRONT,         // the front end: the picture to the screen, menus, input
    CPU,           // the game's code, run by the interpreter (65816)
    CPU_NATIVE,    // snes2cpp: the game's code, translated
    DMA,           // DMA and HDMA (the CPU waits)
    PPU_BG,        // backgrounds, modes 0-6
    PPU_MODE7,     // mode 7's background
    PPU_OBJ,       // sprites
    PPU_WINDOW,    // windows
    PPU_MIX,       // the layers put together: priorities, colour math, brightness
    APU_SPC,       // the sound CPU (SPC700)
    APU_DSP,       // the sound DSP's samples, and the resampling to the output rate
    CHIP,          // a chip in the cartridge (Super FX, SA-1, DSP-1, Cx4, ...)
    PARTS
};

enum Count {
    LINES,         // lines drawn
    SEGMENTS,      // pieces of lines drawn before a change partway along (mid-line)
    BG_DRAWN,      // background lines drawn
    BG_KEPT,       // background lines the same as last time (taken from the cache)
    COUNTS
};

const char* partName(int part);

#ifdef SNES_NO_STATS
static const bool on = false;
inline void setPart(int) {}
inline void count(int, uint32_t = 1) {}
#else
extern bool on;
#ifdef __DJGPP__
extern int current;
void changePart(int part);            // the clock read, the time so far to current
inline void setPart(int part) { changePart(part); }
inline int part() { return current; }
#else
extern std::atomic<int> current;
inline void setPart(int part) { current.store(part, std::memory_order_relaxed); }
inline int part() { return current.load(std::memory_order_relaxed); }
#endif
extern uint32_t counts[COUNTS];
inline void count(int c, uint32_t n = 1) { if (on) counts[c] += n; }
#endif

// For a function that only runs a part measured, kept out of the hot code
// that calls it (so that code is the same as without statistics)
#if defined(__GNUC__)
#define SNES_STATS_COLD __attribute__((noinline, cold))
#elif defined(_MSC_VER)
#define SNES_STATS_COLD __declspec(noinline)
#else
#define SNES_STATS_COLD
#endif

#if defined(__GNUC__)
#define SNES_STATS_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define SNES_STATS_NOINLINE __declspec(noinline)
#else
#define SNES_STATS_NOINLINE
#endif

// The part from here to the end of the block (and back to the one before)
class Scope
{
public:
#ifdef SNES_NO_STATS
    explicit Scope(int) {}
#else
    explicit Scope(int p)
    {
#if defined(__GNUC__)
        if (__builtin_expect(on, 0))
#else
        if (on)
#endif
        { prev = part(); setPart(p); }
    }
    ~Scope() { if (prev >= 0) setPart(prev); }
private:
    int prev = -1;
#endif
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// Turn it on and off (on: starts the clock, desktop builds the thread)
void enable(bool enabled);
// MS-DOS: the clock to use (ticks, and ticks a second); uclock() otherwise
void setClock(uint64_t (*now)(), uint64_t ticksPerSecond);
// The emulator calls this after each frame it ran
void frameDone();

struct Report {
    double seconds = 0;            // wall time this covers
    uint32_t frames = 0;           // frames run in it
    double ms[PARTS] = {};         // each part's time in it, milliseconds
    uint64_t counts[COUNTS] = {};
    // per frame (frames run), ms
    double perFrame(int p) const { return frames ? ms[p] / frames : 0; }
    double emulation() const;      // every part but IDLE and FRONT, ms per frame
};
// The numbers since the last report (or since it was turned on), and a new
// period from now
Report report();
// The report as lines of text for the screen (short, 30 characters or so)
std::vector<std::string> screenLines(const Report& r, double framesPerSecond);
// One line for a log file
std::string logLine(const Report& r);

} // namespace SnesStats

#endif
