#ifndef SDL_GUI_HPP
#define SDL_GUI_HPP

/*
 * NESticle-style GUI for the nes2cpp front end (main.cpp), from WarpNES: a
 * menu bar with drop-down menus and windows for choosing the display mode and
 * configuring input.
 *
 * Everything is drawn in software over the 256x240 RGB565 game picture, so it
 * looks and works the same on MS-DOS (SDL3 DOS port) and Linux/Windows
 * (SDL2). It keeps no SDL state of its own: the front end turns SDL events
 * into GuiEvents (in picture coordinates) and implements GuiHost.
 */

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class InputConfig;

struct GuiEvent
{
    enum Type { MouseMove, MouseDown, MouseUp, MouseWheel, KeyDown, JoyButton };
    Type type;
    int x = 0, y = 0;        // mouse position in picture coordinates
    int button = 0;          // mouse: 1 left, 2 middle, 3 right; joystick: button number
    int wheel = 0;           // MouseWheel: +1 up, -1 down
    int scancode = 0;        // KeyDown: SDL scancode
    bool ctrl = false, shift = false;
    bool repeat = false;     // KeyDown: a key (or pad direction) held down, repeating
    int joystick = -1;       // JoyButton: joystick number (InputConfig numbering)
};

// What the GUI asks of the front end
class GuiHost
{
public:
    virtual ~GuiHost() {}
    virtual std::string gameTitle() = 0;
    virtual bool gameLoaded() const { return true; }
    virtual void resetGame() = 0;
    virtual bool paused() = 0;
    virtual void setPaused(bool on) = 0;
    // Pause (and so go quiet) while the window isn't focused or is minimized
    virtual bool pauseInBackground() { return false; }
    virtual void setPauseInBackground(bool) {}
    // SNES: holding L and R on a pad for about a second opens rewind
    virtual bool lrRewind() { return false; }
    virtual void setLrRewind(bool) {}
    // Performance statistics on the screen (SNES games; F10): on or off, or
    // -1 where the build has none
    virtual int statsShown() { return -1; }
    virtual void toggleStats() {}

    virtual void quit() = 0;

    // Save states, slot 1-4 (loadState doesn't return when it works: the
    // game continues from the state)
    // Rewind menu: snapshots 0..rewindCount()-1, oldest first, and one more
    // (index rewindCount()) for now. rewindThumb: 128x120 RGB565.
    virtual size_t rewindCount() { return 0; }
    virtual const uint16_t* rewindThumb(size_t) { return nullptr; }
    virtual int rewindAge(size_t) { return 0; }     // seconds ago
    virtual void rewindTo(size_t) {}                // index rewindCount(): stay

    // Save the game when quitting, and carry on from there when it's
    // started again
    // Frame skip (SNES games): -1 auto (only when the game can't keep up),
    // 0 off, 1-3 frames skipped after each one drawn
    virtual int frameSkip() { return 0; }
    virtual void setFrameSkip(int) {}
    // Fast forward (hold Tab): 2, 3 or 4 times as fast, or 0 for as fast as it goes
    virtual int fastForwardSpeed() { return 3; }
    virtual void setFastForwardSpeed(int) {}
    // CPU turbo (SNES games): 1 (off), 2 or 3 times the CPU's speed
    virtual int cpuTurbo() { return 1; }
    virtual void setCpuTurbo(int) {}
    // Slow motion (`): 1 (off), 2 (half speed) or 4 (quarter); cycle: the next one
    virtual int slowMotion() { return 1; }
    virtual void cycleSlowMotion() {}
    virtual bool autoResume() { return false; }
    virtual void setAutoResume(bool) {}
    virtual void saveState(int) {}
    virtual void loadState(int) {}
    // Save the game's picture as a PNG (F12)
    virtual void screenshot() {}
    virtual bool stateExists(int) { return false; }
    // Save/load state pickers: slot s (1-4) saved at (seconds since 1970,
    // 0 = empty) and its picture (128x120 RGB565, or null); read again when
    // a picker opens. useStateSlot: the slot picked.
    virtual void refreshStateInfo() {}
    virtual long long stateSavedAt(int) { return 0; }
    virtual const uint16_t* stateThumb(int) { return nullptr; }
    virtual void useStateSlot(int slot, bool save) { if (save) saveState(slot); else loadState(slot); }


    virtual int videoModeCount() = 0;
    virtual std::string videoModeName(int index) = 0;
    virtual int currentVideoMode() = 0;
    virtual bool setVideoMode(int index) = 0;
    virtual std::string videoError() { return ""; }  // why setVideoMode failed
    // Picture options (0 scaling, 1 smoothing, 2 filter: the desktop
    // builds; 3 overscan: every build): the current choice's name, or null
    // when there are none (MS-DOS: 0-2); cycle: next choice
    virtual const char* videoOption(int) { return nullptr; }
    virtual void cycleVideoOption(int) {}
    // The 8-sprites-per-line limit (off: no flicker, all sprites drawn)
    virtual bool spriteLimit() { return true; }
    virtual void setSpriteLimit(bool) {}

    // Sound: volume 0-100 % (of the game's own level), and mute
    virtual int volume() { return 100; }
    virtual void setVolume(int) {}
    virtual bool muted() { return false; }
    virtual void setMuted(bool) {}

    virtual InputConfig& input() = 0;
    virtual void inputChanged() = 0;        // save, reopen joysticks

    // Zapper (light gun) in port 2: 0 = auto (known light-gun games),
    // 1 = on, 2 = off; zapperActive: in use for this game
    virtual int zapperSetting() { return 0; }
    virtual void setZapperSetting(int) {}
    virtual bool zapperActive() { return false; }

    // Four Score (players 3 and 4; SNES games: the Super Multitap): 0 = auto
    // (games known to use it),
    // 1 = on, 2 = off; fourScoreActive: in use for this game
    virtual int fourScoreSetting() { return 0; }
    virtual void setFourScoreSetting(int) {}
    virtual bool fourScoreActive() { return false; }
};

class GuiDialog;

class Gui
{
public:
    explicit Gui(GuiHost& host);
    ~Gui();

    // Menu bar open (the game is paused while it is)
    bool active() const { return barOpen; }
    void open();
    void close();
    void showMessage(const std::string& title, const std::string& text);
    // Full-screen rewind menu (pauses the game like the other menus)
    void openRewind();
    bool rewinding() const;

    // Something to draw over the picture this frame (menus, or just the
    // mouse cursor for a few seconds after the mouse moves)
    bool visible(uint32_t nowMs) const;

    // Returns true when the GUI used the event
    bool handle(const GuiEvent& e, uint32_t nowMs);

    // Draw over a copy of the picture: w x h RGB565; only lines y0..y1-1 are
    // on the screen (VGA mode 13h shows 200 of the 240)
    // scale: pixels is (w * scale) x (h * scale), the GUI drawn that much
    // larger (sharper text on big windows); coordinates stay w x h
    void draw(uint16_t* pixels, int w, int h, int y0, int y1, uint32_t nowMs, int scale = 1);

    // "Paused" label while the game is paused with the menus closed
    void setPausedLabel(bool on) { pausedLabel = on; }
    // Fast forward running: its speed ("3x", "Max"), empty when it isn't
    void setFastForwardLabel(const std::string& s) { ffLabel = s; }
    // Slow motion on: its speed ("1/2", "1/4"), empty when it's off
    void setSlowMotionLabel(const std::string& s) { slowLabel = s; }
    // Performance statistics, a few lines in the top left corner while the
    // menus are closed (none: not shown)
    void setStatsLines(const std::vector<std::string>& lines) { statsLines = lines; }

    // Short on-screen notice for save/load state ("State 1 saved"), shown
    // for a couple of seconds with an icon and a shrinking time bar
    enum ToastKind { TOAST_SAVE, TOAST_LOAD, TOAST_ERROR, TOAST_SOUND, TOAST_REWIND };
    void showToast(const std::string& text, ToastKind kind, uint32_t nowMs);

    // Zapper in use: the mouse aims, so moving it doesn't bring up the menu
    // bar and the left button is the trigger (right click still opens the
    // menus)
    void setZapperMode(bool on) { zapperMode = on; }

    // Draw the GUI's own mouse pointer (MS-DOS); off where the system
    // pointer shows (Linux/Windows)
    void setSoftwareCursor(bool on) { softwareCursor = on; }

    // Should the mouse pointer show? Hidden while the game plays and the
    // mouse hasn't moved for a few seconds (shown while the menus are open)
    bool pointerWanted(uint32_t nowMs) const
    {
        return barOpen || dialog || pendingMessage || (mouseSeen && nowMs - lastMouseMove < 2500);
    }

    GuiHost& host;

private:
    friend class GuiDialog;
    void runMenuItem(int menu, int item);
    int menuAt(int x, int y) const;
    int itemAt(int menu, int x, int y) const;
    void menuBox(int menu, int& x, int& y, int& w, int& h) const;

    bool barOpen = false;
    int openMenu = -1;       // drop-down showing
    int hotItem = -1;
    std::unique_ptr<GuiDialog> dialog;
    std::unique_ptr<GuiDialog> pendingMessage;  // message box over the dialog
    int mouseX = 128, mouseY = 120;
    uint32_t lastMouseMove = 0;
    bool mouseSeen = false;
    bool pausedLabel = false;
    std::string ffLabel, slowLabel;
    std::vector<std::string> statsLines;
    bool zapperMode = false;
    bool softwareCursor = true;
    std::string toastText;
    ToastKind toastKind = TOAST_SAVE;
    uint32_t toastStart = 0;
    bool toastOn = false;
    bool toastShowing(uint32_t nowMs) const;
    void drawToast(uint32_t nowMs);
    int top = 0, bottom = 240;  // visible lines
    int width = 256;
};

#endif // SDL_GUI_HPP
