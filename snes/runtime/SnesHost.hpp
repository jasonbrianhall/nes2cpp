#ifndef SNES2CPP_HOST_HPP
#define SNES2CPP_HOST_HPP

/*
 * SNES games in nes2cpp's own front end (runtime/main.cpp, compiled with
 * SNES2CPP): the menus, rewind, save state pickers, key and joystick
 * remapping, display options and fast forward of the NES games.
 *
 * main.cpp drives the NES Engine (runtime/Engine.hpp); this is the same
 * outside around SnesEngine, so main.cpp only needs a few #ifdefs: run()
 * calls onFrame after every frame, and onFrame throws Engine::Quit or
 * Engine::Reset; save states are asked for (requestSaveState) and taken
 * between frames; loadState doesn't return when it works (the next frame
 * goes on from the state). The picture is ARGB8888 (frameBuffer) or RGB565
 * (frameBuffer565), 256x240; the sound is 16-bit stereo at SAMPLE_RATE.
 *
 * CodeLog is what main.cpp keeps the code record with: here the
 * SNES one (SnesEngine::codeRecord, "BBAAAA STATE" lines; see snes2cpp.py).
 */

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "SnesEngine.hpp"

#ifdef SNES2CPP_STANDALONE
// The ROM a standalone build has (its size, with zeros where it has no data),
// and a bit per byte that it has
void snesStandaloneRom(std::vector<uint8_t>* rom, std::vector<uint8_t>* present);
#endif

class CodeLog
{
public:
    // everything: make trace's log (every piece of ROM code run, not only what
    // had no translation): main.cpp sets NES2CPP_TRACE for it; the SNES
    // build's --interpret does the same, so it changes nothing here
    CodeLog(const std::string& path, bool everything) : path(path) { (void)everything; }
    void setRom(const std::string& sha256) { rom = sha256; }
    void attach(SnesEngine* e);
    bool hasChanges() const;
    void save();
    size_t added() const;                 // ROM entry points logged this session
    size_t ramAdded() const;              // pieces of code in RAM logged this session
    const std::string& file() const { return path; }

private:
    std::string path, rom;
    SnesEngine* engine = nullptr;
};

class SnesHostEngine
{
public:
    struct Quit {};    // thrown from onFrame: stop
    struct Reset {};   // thrown from onFrame: the console's Reset button

    SnesHostEngine(const uint8_t* rom, size_t size, const SnesEngine::BankFn* banks,
                   const SnesEngine::RamNative* ram, int sampleRate);

    void run();                                    // until Quit
    std::function<void()> onFrame;
    uint64_t frameCount() const { return core.frameCount(); }
    bool pal() const { return core.pal(); }
    double framesPerSecond() const { return core.pal() ? 50.007 : 60.0988; }

    // Buttons, player 0-3: bit 15 down = A B Select Start Up Down Left Right X Y L R
    // (SDLInput's order); players 2 and 3 play through the Multitap
    void setButtons(int pad, uint16_t buttons);
    // The front end's four-player switch (the NES build's Four Score): the
    // Super Multitap here. romWantsFourScore: a game known to take four
    // players, by its header title (the front end also tries the file name).
    void setFourScore(bool on) { core.setMultitap(on); }
    bool fourScore() const { return core.multitapOn(); }
    bool romWantsFourScore() const { return snesMultitapGame(core.cartridge().title()); }
    // (RAM code and the SA-1's too; make trace's --interpret notes the
    // background tiles for make tbl, make fuzz's runs don't)
    void setInterpretAll(bool on)
    {
        core.setNative(on ? nullptr : banks);
        core.trackTiles = on && !std::getenv("NES2CPP_TRACE");
    }
#ifdef SNES2CPP_STANDALONE
    static const bool standalone = true;
#else
    static const bool standalone = false;
#endif

    // (ARGB8888 made from the RGB565 picture when it's asked for: the DOS
    // build only shows the RGB565 one)
    const uint32_t* frameBuffer() const { if (frame32Stale) convertFrame(); return frame32.data(); }
    const uint16_t* frameBuffer565() const { return core.frameBuffer(); }
    void useRgb565(bool) {}
    std::vector<int16_t>& audio() { return sound; }

    // Save states: asked for, then made between frames
    bool saveStatesSupported() const { return true; }
    void requestSaveState() { saveAsked = true; }
    bool saveStatePending() const { return saveAsked; }
    bool takeSavedState(std::vector<uint8_t>& out);
    bool loadState(const std::vector<uint8_t>& data, std::string& error);   // doesn't return when it works
    void setGameId(uint32_t) {}

    bool hasBattery() { return core.cartridge().sramSize() != 0; }
    uint8_t* batteryRam() { return core.cartridge().sramData(); }
    size_t batteryRamSize() { return core.cartridge().sramSize(); }

    // Frame skipping: the next frames aren't drawn (see SnesEngine)
    void setSkipDraw(bool on) { core.setSkipDraw(on); }
    // CPU turbo: 1 off, 2 or 3 (see SnesEngine)
    void setCpuTurbo(int n) { core.setCpuTurbo(n); }
    int cpuTurbo() const { return core.cpuTurbo(); }

    // NES things the front end asks for: nothing on the SNES
    void setSpriteLimit(bool) {}
    void setZapper(bool, int = -1, int = -1, bool = false) {}
    bool preciseNmi = false;

    std::string stopReason;                        // a standalone build reached code with no translation
    CodeLog* codeLog = nullptr;
    SnesEngine core;

private:
    struct Loaded {};                              // a state was loaded: on with the next frame
    const SnesEngine::BankFn* banks;
    mutable std::vector<uint32_t> frame32;
    mutable bool frame32Stale = true;
    std::vector<int16_t> sound;
    bool saveAsked = false, saved = false;
    std::vector<uint8_t> savedState;
    void convertFrame() const;
};

typedef SnesHostEngine Engine;

#endif
