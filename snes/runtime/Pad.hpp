#ifndef SNES_PAD_HPP
#define SNES_PAD_HPP

/*
 * A standard SNES controller: 12 buttons, read 16 bits at a time (by the
 * auto-read at vblank into $4218-$421F, or bit by bit from $4016/$4017).
 *
 * The front end sets the buttons through setButtonState(Player, button,
 * bool) as for the NES: 0-7 are the NES ones (A, B, Select, Start, the
 * D-pad), 8-11 X, Y, L and R (SDLInput's SNES bindings).
 */

#include <cctype>
#include <cstdint>
#include <string>
#include "StateIO.hpp"

// The same enums ControllerSDL.hpp has (and guards), so the core builds
// without SDL (tools/snes-run)
#ifndef CONTROLLER_ENUMS_INCLUDED
#define CONTROLLER_ENUMS_INCLUDED
enum ControllerButton
{
    BUTTON_A      = 0,
    BUTTON_B      = 1,
    BUTTON_SELECT = 2,
    BUTTON_START  = 3,
    BUTTON_UP     = 4,
    BUTTON_DOWN   = 5,
    BUTTON_LEFT   = 6,
    BUTTON_RIGHT  = 7
};
#ifndef PLAYER_ENUM_DEFINED
#define PLAYER_ENUM_DEFINED
enum Player
{
    PLAYER_1 = 0,
    PLAYER_2 = 1
};
#endif
#endif

enum SNESButton
{
    SNES_B = 0, SNES_Y, SNES_SELECT, SNES_START,
    SNES_UP, SNES_DOWN, SNES_LEFT, SNES_RIGHT,
    SNES_A, SNES_X, SNES_L, SNES_R,
    SNES_BUTTONS
};

class SNESPad
{
public:
    void setButtonState(Player, ControllerButton b, bool down)
    {
        static const SNESButton fromIndex[12] = { SNES_A, SNES_B, SNES_SELECT, SNES_START,
                                                  SNES_UP, SNES_DOWN, SNES_LEFT, SNES_RIGHT,
                                                  SNES_X, SNES_Y, SNES_L, SNES_R };
        if ((int)b >= 0 && (int)b < 12) setSNESButton(fromIndex[b], down);
    }
    void setSNESButton(SNESButton b, bool down)
    {
        uint16_t bit = 0x8000 >> b;
        held = down ? (held | bit) : (held & ~bit);
    }
    // The 16 bits as the auto-read stores them: B Y Sel St U D L R A X L R 0 0 0 0
    uint16_t bits() const { return held; }

    // Serial port ($4016 strobe, $4016/$4017 data bit 0)
    void strobe(bool on) { latching = on; if (on) shift = held; }
    bool latched() const { return latching; }
    // The joypad auto-read latches the pad and clocks its 16 bits out, so a
    // read of $4016/$4017 after it gets the 1s a standard pad shifts in after
    // its buttons (games check that bit to see whether a pad is plugged in:
    // Super Mario All-Stars reads pad 2 for player 1 when it reads 0)
    void autoRead() { latching = false; shift = 0xFFFF; }
    uint8_t serialBit()
    {
        if (latching) shift = held;
        uint8_t b = (shift & 0x8000) ? 1 : 0;
        shift = (uint16_t)((shift << 1) | 1);
        return b;
    }

    void serialize(StateIO& s) { s.pod(held); s.pod(shift); s.pod(latching); }

private:
    uint16_t held = 0, shift = 0;
    bool latching = false;
};

// Games known to take four or more players through the Super Multitap, by
// a piece of the ROM's file name or of its header title (either will do)
inline bool snesMultitapGame(std::string n)
{
    for (auto& c : n) c = (char)tolower((unsigned char)c);
    static const char* const names[] = {
        "super tetris 3", "super bomberman", "bomberman b-daman", "b-daman", "secret of mana",
        "seiken densetsu", "nba jam", "nba hang time", "nba hangtime", "nba give", "fifa",
        "saturday night slam", "muscle bomber", "micro machines", "street racer", "top gear 3000",
        "barkley", "wacky sports", "smash tennis", "super family tennis",
    };
    for (const char* k : names)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

#endif
