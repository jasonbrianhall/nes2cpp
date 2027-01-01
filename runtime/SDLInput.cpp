/*
 * Controller input for the front end. See SDLInput.hpp. From WarpNES.
 */
#include "SDLInput.hpp"
#include "SimpleINI.hpp"

#include <cstdio>
#include <cstring>

static const char* const buttonNames[INPUT_BINDINGS] = {
    "A", "B", "Select", "Start", "Up", "Down", "Left", "Right", "Turbo A", "Turbo B",
    "Rewind", "Back 5s",
#ifdef SNES2CPP
    "X", "Y", "L", "R",
#endif
};
static const char* const buttonKeys[INPUT_BINDINGS] = {
    "a", "b", "select", "start", "up", "down", "left", "right", "turbo_a", "turbo_b",
    "rewind", "rewind_quick",
#ifdef SNES2CPP
    "x", "y", "l", "r",
#endif
};

static const int JOY_DEADZONE = 8000;

InputConfig::InputConfig() : joyCount(0)
{
    for (int i = 0; i < MAX_JOYSTICKS; i++) joy[i] = nullptr;
    for (int p = 0; p < INPUT_PLAYERS; p++) setDefaults(p);
}

void InputConfig::setDefaults(int p)
{
    PlayerInput& in = player[p];
#ifdef SNES2CPP
    // SNES games. Player 1: nes2cpp's usual keys (X = A, Z = B, Right Shift =
    // Select, Enter = Start) and S A = X Y, Q W = L R, the arrows; turbo on
    // V C, rewind on Backspace and Backslash. Player 2 (as WarpSNES): I J K L
    // the directions, N M = B A, H U = Y X, Y O = L R, 7 8 = Select Start.
    // Players 3 and 4 (the Multitap): their joysticks only, no keys (they
    // can be given some in the Input menu).
    if (p >= 2) {
        memset(in.key, 0, sizeof(in.key));
    } else if (p == 0) {
        const int keys[INPUT_BINDINGS] = {
            SDL_SCANCODE_X, SDL_SCANCODE_Z, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_RETURN,
            SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
            SDL_SCANCODE_V, SDL_SCANCODE_C,
            SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_BACKSLASH,
            SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_Q, SDL_SCANCODE_W
        };
        memcpy(in.key, keys, sizeof(keys));
    } else {
        const int keys[INPUT_BINDINGS] = {
            SDL_SCANCODE_M, SDL_SCANCODE_N, SDL_SCANCODE_7, SDL_SCANCODE_8,
            SDL_SCANCODE_I, SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_L,
            0, 0,
            0, 0,
            SDL_SCANCODE_U, SDL_SCANCODE_H, SDL_SCANCODE_Y, SDL_SCANCODE_O
        };
        memcpy(in.key, keys, sizeof(keys));
    }
    in.joystick = p;
    // A SNES-style USB pad: B 0, A 1, Y 2, X 3, L 4, R 5, Select 8, Start 9;
    // the shoulder buttons are L and R, so turbo and rewind are unset
    const int buttons[INPUT_BINDINGS] = { 1, 0, 8, 9, -1, -1, -1, -1, -1, -1, -1, -1, 3, 2, 4, 5 };
    memcpy(in.joyButton, buttons, sizeof(buttons));
    in.turboRate = 2;
#else
    if (p == 0) {
        // nes2cpp's usual keys: X = A, Z = B, Right Shift = Select, Enter = Start
        // (turbo: the keys beside B and A, Z X C V = B A TurboB TurboA)
        const int keys[INPUT_BINDINGS] = {
            SDL_SCANCODE_X, SDL_SCANCODE_Z, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_RETURN,
            SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
            SDL_SCANCODE_V, SDL_SCANCODE_C,
            SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_BACKSLASH
        };
        memcpy(in.key, keys, sizeof(keys));
    } else if (p == 1) {
        // (turbo: below B and A, J K = B A, N M = TurboB TurboA)
        const int keys[INPUT_BINDINGS] = {
            SDL_SCANCODE_K, SDL_SCANCODE_J, SDL_SCANCODE_U, SDL_SCANCODE_I,
            SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_A, SDL_SCANCODE_D,
            SDL_SCANCODE_M, SDL_SCANCODE_N,
            0, 0
        };
        memcpy(in.key, keys, sizeof(keys));
    } else if (p == 2) {
        // Player 3 (Four Score): the numeric keypad, 8 5 4 6 the directions,
        // 0 = B, . = A, 7 9 = Select Start, no turbo
        const int keys[INPUT_BINDINGS] = {
            SDL_SCANCODE_KP_PERIOD, SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_7, SDL_SCANCODE_KP_9,
            SDL_SCANCODE_KP_8, SDL_SCANCODE_KP_5, SDL_SCANCODE_KP_4, SDL_SCANCODE_KP_6,
            0, 0,
            0, 0
        };
        memcpy(in.key, keys, sizeof(keys));
    } else {
        // Player 4: no keys (a keyboard has no room left); its joystick
        memset(in.key, 0, sizeof(in.key));
    }
    in.joystick = p;  // player 1: first joystick, player 2: second, and so on
    // A on button 1, B on button 0 (the old defaults), Select 8, Start 9;
    // directions on the stick/hat; Turbo A on 3, Turbo B on 2 (a SNES-style
    // pad's X and Y; a Gravis GamePad Pro's X and Y; a 4-button stick's 4, 3);
    // rewind menu on 4 and quick rewind on 5 (L1 and R1 on most pads)
    const int buttons[INPUT_BINDINGS] = { 1, 0, 8, 9, -1, -1, -1, -1, 3, 2, 4, 5 };
    memcpy(in.joyButton, buttons, sizeof(buttons));
    in.turboRate = 2;
#endif
}

void InputConfig::load(SimpleINI& ini)
{
    for (int p = 0; p < INPUT_PLAYERS; p++) {
        char name[48];
        PlayerInput& in = player[p];
        snprintf(name, sizeof(name), "p%d_joystick", p + 1);
        in.joystick = ini.getInt("input", name, in.joystick);
        snprintf(name, sizeof(name), "p%d_turbo_rate", p + 1);
        in.turboRate = ini.getInt("input", name, in.turboRate);
        if (in.turboRate < TURBO_RATE_MIN || in.turboRate > TURBO_RATE_MAX) in.turboRate = 2;
        for (int b = 0; b < INPUT_BINDINGS; b++) {
            snprintf(name, sizeof(name), "p%d_key_%s", p + 1, buttonKeys[b]);
            in.key[b] = ini.getInt("input", name, in.key[b]);
            snprintf(name, sizeof(name), "p%d_joy_%s", p + 1, buttonKeys[b]);
            in.joyButton[b] = ini.getInt("input", name, in.joyButton[b]);
        }
    }
}

void InputConfig::save(SimpleINI& ini) const
{
    for (int p = 0; p < INPUT_PLAYERS; p++) {
        char name[48];
        const PlayerInput& in = player[p];
        snprintf(name, sizeof(name), "p%d_joystick", p + 1);
        ini.setInt("input", name, in.joystick);
        snprintf(name, sizeof(name), "p%d_turbo_rate", p + 1);
        ini.setInt("input", name, in.turboRate);
        for (int b = 0; b < INPUT_BINDINGS; b++) {
            snprintf(name, sizeof(name), "p%d_key_%s", p + 1, buttonKeys[b]);
            ini.setInt("input", name, in.key[b]);
            snprintf(name, sizeof(name), "p%d_joy_%s", p + 1, buttonKeys[b]);
            ini.setInt("input", name, in.joyButton[b]);
        }
    }
}

void InputConfig::openJoysticks()
{
    closeJoysticks();
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n && joyCount < MAX_JOYSTICKS; i++) {
        SDL_Joystick* j = SDL_JoystickOpen(i);
        if (j) {
            joy[joyCount++] = j;
            printf("Joystick %d: %s\n", joyCount, SDL_JoystickName(j) ? SDL_JoystickName(j) : "?");
        }
    }
}

void InputConfig::closeJoysticks()
{
    for (int i = 0; i < joyCount; i++) {
        if (joy[i]) SDL_JoystickClose(joy[i]);
        joy[i] = nullptr;
    }
    joyCount = 0;
}

int InputConfig::joystickCount() const { return joyCount; }

std::string InputConfig::joystickName(int index) const
{
    if (index < 0 || index >= joyCount || !joy[index]) return "";
    const char* n = SDL_JoystickName(joy[index]);
    return n ? n : "Joystick";
}

int InputConfig::joystickIndexFromID(SDL_JoystickID id) const
{
    for (int i = 0; i < joyCount; i++)
        if (joy[i] && SDL_JoystickInstanceID(joy[i]) == id) return i;
    return -1;
}

bool InputConfig::joyButtonHeld(int j, int b) const
{
    if (j < 0 || j >= joyCount || !joy[j] || b < 0 || b >= SDL_JoystickNumButtons(joy[j])) return false;
    return SDL_JoystickGetButton(joy[j], b) != 0;
}

bool InputConfig::keyIs(int scancode, int b) const
{
    if (b < 0 || b >= INPUT_BINDINGS || scancode <= 0) return false;
    for (int p = 0; p < INPUT_PLAYERS; p++)
        if (player[p].key[b] == scancode) return true;
    return false;
}

bool InputConfig::joyButtonIs(int j, int button, int b) const
{
    if (b < 0 || b >= INPUT_BINDINGS || j < 0 || button < 0) return false;
    for (int p = 0; p < INPUT_PLAYERS; p++)
        if (player[p].joystick == j && player[p].joyButton[b] == button) return true;
    return false;
}

void InputConfig::held(int p, const Uint8* keys, bool held[INPUT_BINDINGS]) const
{
    const PlayerInput& in = player[p];
    for (int b = 0; b < INPUT_BINDINGS; b++)
        held[b] = keys && in.key[b] > 0 && in.key[b] < SDL_NUM_SCANCODES && keys[in.key[b]];

    SDL_Joystick* j = (in.joystick >= 0 && in.joystick < joyCount) ? joy[in.joystick] : nullptr;
    if (j) {
        int buttons = SDL_JoystickNumButtons(j);
        for (int b = 0; b < INPUT_BINDINGS; b++) {
            int jb = in.joyButton[b];
            if (jb >= 0 && jb < buttons && SDL_JoystickGetButton(j, jb)) held[b] = true;
        }

        // Directions: first stick and first hat
        if (SDL_JoystickNumAxes(j) >= 2) {
            int x = SDL_JoystickGetAxis(j, 0), y = SDL_JoystickGetAxis(j, 1);
            if (x < -JOY_DEADZONE) held[6] = true;
            if (x > JOY_DEADZONE) held[7] = true;
            if (y < -JOY_DEADZONE) held[4] = true;
            if (y > JOY_DEADZONE) held[5] = true;
        }
        if (SDL_JoystickNumHats(j) >= 1) {
            Uint8 h = SDL_JoystickGetHat(j, 0);
            if (h & SDL_HAT_UP) held[4] = true;
            if (h & SDL_HAT_DOWN) held[5] = true;
            if (h & SDL_HAT_LEFT) held[6] = true;
            if (h & SDL_HAT_RIGHT) held[7] = true;
        }
    }
}

void InputConfig::read(int p, const Uint8* keys, bool out[PAD_BUTTONS]) const
{
    const PlayerInput& in = player[p];
    bool held[INPUT_BINDINGS];
    this->held(p, keys, held);

    for (int b = 0; b < NES_BUTTONS; b++) out[b] = held[b];
#ifdef SNES2CPP
    for (int b = NES_BUTTONS; b < PAD_BUTTONS; b++) out[b] = held[PAD_X + b - NES_BUTTONS];
#endif
    // Turbo: pressed for turboRate frames, released for turboRate frames,
    // starting pressed the frame the turbo button goes down
    int rate = in.turboRate >= TURBO_RATE_MIN && in.turboRate <= TURBO_RATE_MAX ? in.turboRate : 2;
    for (int t = 0; t < 2; t++) {
        bool h = held[TURBO_A + t];
        if (h && !turboWasHeld[p][t]) turboStart[p][t] = turboFrame;
        turboWasHeld[p][t] = h;
        if (h && ((turboFrame - turboStart[p][t]) / rate) % 2 == 0) out[t] = true;   // out[0] A, out[1] B
    }
}

std::string InputConfig::turboRateName(int rate)
{
    switch (rate) {
        case 1: return "30/s";
        case 2: return "15/s";
        case 3: return "10/s";
        case 4: return "7.5/s";
        default: return "?";
    }
}

const char* InputConfig::buttonName(int b)
{
    return (b >= 0 && b < INPUT_BINDINGS) ? buttonNames[b] : "?";
}

std::string InputConfig::keyName(int scancode)
{
    if (scancode <= 0) return "(none)";
    const char* n = SDL_GetScancodeName((SDL_Scancode)scancode);
    if (!n || !*n) {
        char buf[24];
        snprintf(buf, sizeof(buf), "Key %d", scancode);
        return buf;
    }
    return n;
}
