#ifndef SDL_INPUT_HPP
#define SDL_INPUT_HPP

/*
 * Controller input for the front end (main.cpp), from WarpNES: which keys and
 * joystick buttons drive each NES controller, configurable from the GUI
 * (Input menu) and kept in the game's .cfg file.
 *
 * Each NES button has one keyboard key, and each player can have a joystick:
 * its stick and first hat give the directions, and A/B/Select/Start (and
 * optionally the directions too) can be bound to its buttons.
 *
 * Turbo A and Turbo B are two more bindings (a key and a joystick button
 * each): held, they press and release A or B on their own, turboRate frames
 * pressed then turboRate frames released (2: 15 presses a second at 60 fps).
 */

#include <SDL2/SDL.h>
#include <string>

class SimpleINI;

enum { NES_BUTTONS = 8 };   // A, B, Select, Start, Up, Down, Left, Right (ControllerButton order)
// the NES buttons, then the turbo buttons, then rewind: the rewind menu and
// quick rewind (back about 5 seconds), L1 and R1 on most pads
enum { TURBO_A = 8, TURBO_B = 9, REWIND_MENU = 10, REWIND_QUICK = 11 };
#ifdef SNES2CPP
// SNES games (snes2cpp): the SNES pad's X, Y, L and R as well, as in
// WarpNES's WarpSNES build. The pad's buttons are read as 0-7 (the NES ones)
// and 8-11 (X, Y, L, R): PAD_BUTTONS.
enum { PAD_X = 12, PAD_Y = 13, PAD_L = 14, PAD_R = 15, INPUT_BINDINGS = 16, PAD_BUTTONS = 12 };
#else
enum { INPUT_BINDINGS = 12, PAD_BUTTONS = NES_BUTTONS };
#endif
enum { TURBO_RATE_MIN = 1, TURBO_RATE_MAX = 4 };
// Players with their own controls: NES games have 4 (players 3 and 4
// play through the Four Score), SNES games 2
#ifdef SNES2CPP
enum { INPUT_PLAYERS = 2 };
#else
enum { INPUT_PLAYERS = 4 };
#endif

struct PlayerInput
{
    int key[INPUT_BINDINGS];        // SDL scancode, 0 = none
    int joystick;                   // joystick number (0, 1, ...), -1 = none
    int joyButton[INPUT_BINDINGS];  // joystick button, -1 = none (directions: stick/hat)
    int turboRate;                  // frames on, then frames off
};

class InputConfig
{
public:
    PlayerInput player[INPUT_PLAYERS];

    InputConfig();
    void setDefaults(int p);
    void load(SimpleINI& ini);
    void save(SimpleINI& ini) const;

    // Joysticks: opened at startup and when the configuration changes.
    void openJoysticks();
    void closeJoysticks();
    int joystickCount() const;
    std::string joystickName(int index) const;
    // Joystick number (0, 1, ...) for an SDL joystick instance ID, or -1
    int joystickIndexFromID(SDL_JoystickID id) const;
    // Button b of joystick j held (false when there's no such joystick)
    bool joyButtonHeld(int j, int b) const;
    // Is a key press (SDL scancode) or joystick j's button press binding b
    // of any player? For presses too short to be seen held at a frame.
    bool keyIs(int scancode, int b) const;
    bool joyButtonIs(int j, int button, int b) const;

    // Current state of player p's pad buttons (PAD_BUTTONS of them: the
    // NES ones, then X, Y, L, R for SNES games), from the keyboard state and
    // the joysticks.
    void read(int p, const Uint8* keys, bool out[PAD_BUTTONS]) const;
    // Every binding of player p, without turbo: held or not. keys null:
    // the joystick only.
    void held(int p, const Uint8* keys, bool out[INPUT_BINDINGS]) const;
    // Once per emulated frame: moves the turbo buttons on.
    void nextFrame() { turboFrame++; }
    // Turbo presses a second at 60 fps, e.g. "15/s"
    static std::string turboRateName(int rate);

    static const char* buttonName(int b);
    static std::string keyName(int scancode);

private:
    enum { MAX_JOYSTICKS = 4 };
    SDL_Joystick* joy[MAX_JOYSTICKS];
    int joyCount;
    unsigned turboFrame = 0;
    // per player, Turbo A / Turbo B: held last frame, and the frame it went down
    mutable bool turboWasHeld[INPUT_PLAYERS][2] = {};
    mutable unsigned turboStart[INPUT_PLAYERS][2] = {};
};

#endif // SDL_INPUT_HPP
