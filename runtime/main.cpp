// nes2cpp runtime host.
//
// Desktop: SDL2 window + renderer.
// MS-DOS (DJGPP): SDL3's DOS port through WarpNES's SDL2 compat header; the
// frame goes straight to the VESA/VGA screen via DOSVideo.cpp.
//
// Menus as in WarpNES (SDLGui): Esc opens them and pauses the game. Key and
// joystick bindings and the display mode are kept in <program>.cfg.
//
//   GAME [--scale N] [--mute]
//   GAME --headless FRAMES out.ppm [--press F1-F2:BUTTONS ...]
//   GAME --rom other.nes ...      (use a ROM file instead of the embedded one)

#include <SDL2/SDL.h>
#ifdef __DJGPP__
#include <SDL3/SDL_main.h>
#include <crt0.h>
#include "DOSVideo.hpp"
// DJGPP's default stack is 256 KB; leave room for the generated code and SDL
unsigned _stklen = 1024 * 1024;
#endif

#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <fstream>
#include <memory>
#include <iterator>
#include <string>
#include <vector>

#include "Engine.hpp"
#include "SDLGui.hpp"
#include "SDLInput.hpp"
#include "SimpleINI.hpp"

// rom_data.cpp (generated from the ROM at build time)
extern const unsigned char kEmbeddedRom[];
extern const unsigned long kEmbeddedRomSize;
extern const char kGameTitle[];

enum Button : uint8_t { BTN_A = 0x80, BTN_B = 0x40, BTN_SELECT = 0x20, BTN_START = 0x10,
                        BTN_UP = 0x08, BTN_DOWN = 0x04, BTN_LEFT = 0x02, BTN_RIGHT = 0x01 };

static const int SAMPLE_RATE = 44100;

static std::vector<uint8_t> readFile(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open %s\n", path); std::exit(1); }
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

static void writePPM(const char* path, const uint32_t* fb)
{
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n256 240\n255\n");
    for (int k = 0; k < 256 * 240; k++)
    {
        uint8_t rgb[3] = {(uint8_t)(fb[k] >> 16), (uint8_t)(fb[k] >> 8), (uint8_t)fb[k]};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

// "START" or "RIGHT+A"
static uint8_t parseButtons(const std::string& s)
{
    uint8_t b = 0;
    size_t start = 0;
    for (;;)
    {
        size_t end = s.find('+', start);
        std::string name = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (name == "A") b |= BTN_A;
        else if (name == "B") b |= BTN_B;
        else if (name == "SELECT") b |= BTN_SELECT;
        else if (name == "START") b |= BTN_START;
        else if (name == "UP") b |= BTN_UP;
        else if (name == "DOWN") b |= BTN_DOWN;
        else if (name == "LEFT") b |= BTN_LEFT;
        else if (name == "RIGHT") b |= BTN_RIGHT;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return b;
}

struct Press { unsigned long long from, to; uint8_t buttons; };

static int runHeadless(Engine& engine, unsigned long long frames, const char* out, const std::vector<Press>& presses)
{
    engine.onFrame = [&]() {
        uint8_t b = 0;
        for (const Press& p : presses)
            if (engine.frameCount() >= p.from && engine.frameCount() <= p.to) b |= p.buttons;
        engine.setButtons(0, b);
        engine.audio().clear();
        if (engine.frameCount() >= frames)
        {
            writePPM(out, engine.frameBuffer());
            throw Engine::Quit{};
        }
    };
    try { engine.run(); } catch (const Engine::Quit&) {}
    std::printf("wrote %s after %llu frames\n", out, frames);
    return 0;
}

// ---------------------------------------------------------------- audio
// The engine produces one frame of samples at a time; the audio callback
// drains them from this ring buffer.
static int16_t ring[SAMPLE_RATE / 2];
static const int RING_SIZE = sizeof(ring) / sizeof(ring[0]);
static int ringRead = 0, ringWrite = 0;

static int ringFill() { return (ringWrite - ringRead + RING_SIZE) % RING_SIZE; }

static void audioCallback(void*, Uint8* stream, int len)
{
    int16_t* out = (int16_t*)stream;
    int count = len / 2;
    for (int k = 0; k < count; k++)
    {
        if (ringRead != ringWrite) { out[k] = ring[ringRead]; ringRead = (ringRead + 1) % RING_SIZE; }
        else out[k] = 0;
    }
}

static void pushAudio(std::vector<int16_t>& samples, bool enabled)
{
    if (enabled)
    {
        SDL_LockAudio();
        // keep latency bounded: drop the frame if more than ~6 frames are queued
        if (ringFill() < SAMPLE_RATE / 60 * 6)
            for (int16_t s : samples)
            {
                int next = (ringWrite + 1) % RING_SIZE;
                if (next == ringRead) break;
                ring[ringWrite] = s;
                ringWrite = next;
            }
        SDL_UnlockAudio();
    }
    samples.clear();
}

// ---------------------------------------------------------------- front end
namespace
{
// <program>.cfg next to the program (GAME.EXE -> GAME.CFG)
std::string configPath(const char* argv0)
{
    std::string p = argv0 && *argv0 ? argv0 : "game";
    size_t slash = p.find_last_of("/\\"), dot = p.find_last_of('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) p = p.substr(0, dot);
#ifdef __DJGPP__
    return p + ".CFG";
#else
    return p + ".cfg";
#endif
}

// Light-gun games, recognised by name (as in WarpNES)
bool isLightGunGame(std::string n)
{
    for (auto& c : n) c = (char)std::tolower((unsigned char)c);
    static const char* names[] = {
        "duck hunt", "duckhunt", "duck_hunt", "hogan", "wild gunman", "wildgunman", "wild_gunman",
        "gumshoe", "barker bill", "shooting range", "freedom force", "mechanized attack",
        "to the earth", "chiller", "baby boomer", "laser invasion",
    };
    for (const char* k : names)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

class FrontEnd : public GuiHost
{
public:
    Engine& engine;
    Gui gui;
    InputConfig inputConfig;
    SimpleINI settings;
    std::string cfgPath;
    SDL_Window* window = nullptr;
    bool quitRequested = false, resetRequested = false, isPaused = false;
    // Zapper: aimed with the mouse, left button fires
    int zapper = 0;                       // 0 auto, 1 on, 2 off ([input] zapper)
    bool lightGunGame = false;
    int mouseX = -1, mouseY = -1;         // picture coordinates, -1 = none yet
    bool mouseLeftDown = false;
    int triggerHold = 0;                  // a quick click still holds the trigger for a few frames
#ifdef __DJGPP__
    uint16_t guiBuffer[256 * 240];
#else
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* texture = nullptr;      // the game picture (ARGB8888)
    SDL_Texture* texture565 = nullptr;   // the picture with the menus over it
    uint16_t guiBuffer[256 * 240];
    int windowScale = 3;
    bool fullscreen = false;
#endif

    FrontEnd(Engine& e, const std::string& cfg) : engine(e), gui(*this), cfgPath(cfg)
    {
        settings.loadFromFile(cfgPath);
        inputConfig.load(settings);
        zapper = settings.getInt("input", "zapper", 0);
        if (zapper < 0 || zapper > 2) zapper = 0;
        lightGunGame = isLightGunGame(kGameTitle);
#ifndef __DJGPP__
        gui.setSoftwareCursor(false);     // the system pointer shows
#endif
    }

    // ---- GuiHost
    std::string gameTitle() override { return kGameTitle; }
    void resetGame() override { resetRequested = true; isPaused = false; }
    bool paused() override { return isPaused; }
    void setPaused(bool on) override { isPaused = on; }
    void quit() override { quitRequested = true; }
    InputConfig& input() override { return inputConfig; }
    void inputChanged() override
    {
        inputConfig.save(settings);
        save();
        inputConfig.openJoysticks();
    }
    void save() { settings.saveToFile(cfgPath); }

    int zapperSetting() override { return zapper; }
    void setZapperSetting(int v) override
    {
        zapper = v;
        settings.setInt("input", "zapper", v);
        save();
    }
    bool zapperActive() override { return zapper == 1 || (zapper == 0 && lightGunGame); }

    void zapperButton(const GuiEvent& ge)
    {
        if (ge.button != 1) return;
        if (ge.type == GuiEvent::MouseDown) { mouseLeftDown = true; triggerHold = 3; }
        else mouseLeftDown = false;
    }

    // Aim and trigger for this frame (released while menus are up or paused)
    void updateZapper(bool playing)
    {
        bool on = zapperActive();
        gui.setZapperMode(on);
#ifndef __DJGPP__
        // aiming: the crosshair replaces the system pointer over the picture
        SDL_ShowCursor((on && playing) ? SDL_DISABLE : SDL_ENABLE);
#endif
        if (!on) { engine.setZapper(false); return; }
        bool onPicture = mouseX >= 0 && mouseX < 256 && mouseY >= 0 && mouseY < 240;
        bool trigger = playing && (mouseLeftDown || triggerHold > 0);
        if (playing && triggerHold > 0) triggerHold--;
        engine.setZapper(true, onPicture ? mouseX : -1, onPicture ? mouseY : -1, trigger);
    }

    // Crosshair on what is shown (the Zapper itself looks at the PPU's picture)
    void drawCrosshair(uint16_t* buf)
    {
        if (!zapperActive() || gui.active()) return;
        int cx = mouseX, cy = mouseY;
        if (cx < 0 || cx >= 256 || cy < 0 || cy >= 240) return;
        auto put = [&](int x, int y, uint16_t c) {
            if (x >= 0 && x < 256 && y >= 0 && y < 240) buf[y * 256 + x] = c;
        };
        for (int d = 2; d <= 6; d++)
        {
            // black edges first, so the red shows on light backgrounds too
            put(cx - d, cy - 1, 0); put(cx - d, cy + 1, 0);
            put(cx + d, cy - 1, 0); put(cx + d, cy + 1, 0);
            put(cx - 1, cy - d, 0); put(cx + 1, cy - d, 0);
            put(cx - 1, cy + d, 0); put(cx + 1, cy + d, 0);
        }
        for (int d = 2; d <= 6; d++)
        {
            put(cx - d, cy, 0xF800); put(cx + d, cy, 0xF800);
            put(cx, cy - d, 0xF800); put(cx, cy + d, 0xF800);
        }
        put(cx, cy, 0xF800);
    }

#ifdef __DJGPP__
    int videoModeCount() override { return dos_mode_count(); }
    std::string videoModeName(int index) override
    {
        char buf[64];
        dos_mode_name(index, buf, sizeof(buf));
        return buf;
    }
    int currentVideoMode() override { return dos_current_mode(window); }
    bool setVideoMode(int index) override
    {
        if (!dos_set_mode(window, index)) return false;
        char id[32];
        dos_mode_id(index, id, sizeof(id));
        settings.setString("video", "dos_mode", id);
        save();
        return true;
    }
    std::string videoError() override { const char* e = SDL_GetError(); return e ? e : ""; }
#else
    int videoModeCount() override { return 5; }
    std::string videoModeName(int index) override
    {
        return index < 4 ? "Window " + std::to_string(index + 1) + "x" : "Full screen";
    }
    int currentVideoMode() override { return fullscreen ? 4 : windowScale - 1; }
    bool setVideoMode(int index) override
    {
        if (index == 4)
        {
            if (SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) return false;
            fullscreen = true;
        }
        else
        {
            if (fullscreen) SDL_SetWindowFullscreen(window, 0);
            fullscreen = false;
            windowScale = index + 1;
            SDL_SetWindowSize(window, 256 * windowScale, 240 * windowScale);
            SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        }
        settings.setInt("video", "window_scale", windowScale);
        settings.setInt("video", "fullscreen", fullscreen ? 1 : 0);
        save();
        return true;
    }
    std::string videoError() override { const char* e = SDL_GetError(); return e ? e : ""; }
#endif

    // ---- events
    void hotkey(int sc, bool ctrl, bool alt)
    {
        if (alt && sc == SDL_SCANCODE_X) { quitRequested = true; return; }
        if (sc == SDL_SCANCODE_ESCAPE) { gui.open(); return; }
        if (ctrl && sc == SDL_SCANCODE_R) { resetGame(); return; }
        if (ctrl && sc == SDL_SCANCODE_P) { isPaused = !isPaused; return; }
#ifndef __DJGPP__
        if (sc == SDL_SCANCODE_F11) { setVideoMode(fullscreen ? windowScale - 1 : 4); return; }
#endif
    }

    void mouseToPicture(float x, float y, int* px, int* py)
    {
#ifdef __DJGPP__
        dos_screen_to_picture(x, y, px, py);
#else
        // SDL_RenderSetLogicalSize already turned window positions into
        // picture positions
        *px = (int)x;
        *py = (int)y;
#endif
    }

    void handleEvent(const SDL_Event& event, uint32_t now)
    {
        GuiEvent ge;
        switch (event.type)
        {
        case SDL_QUIT:
            quitRequested = true;
            break;
        case SDL_KEYDOWN:
        {
#if SDL_MAJOR_VERSION >= 3
            int sc = event.key.scancode;
            int mod = event.key.mod;
#else
            int sc = event.key.keysym.scancode;
            int mod = event.key.keysym.mod;
#endif
            ge.type = GuiEvent::KeyDown;
            ge.scancode = sc;
            ge.ctrl = (mod & KMOD_CTRL) != 0;
            ge.shift = (mod & KMOD_SHIFT) != 0;
            bool alt = (mod & KMOD_ALT) != 0;
            if (alt && sc == SDL_SCANCODE_X) { quitRequested = true; break; }
            if (gui.active()) gui.handle(ge, now);
            else if (!event.key.repeat) hotkey(sc, ge.ctrl, alt);
            break;
        }
#if SDL_MAJOR_VERSION >= 3
        case SDL_EVENT_MOUSE_MOTION:
            ge.type = GuiEvent::MouseMove;
            mouseToPicture(event.motion.x, event.motion.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            gui.handle(ge, now);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            ge.type = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? GuiEvent::MouseDown : GuiEvent::MouseUp;
            ge.button = event.button.button;
            mouseToPicture(event.button.x, event.button.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            if (!gui.handle(ge, now)) zapperButton(ge);
            else if (ge.type == GuiEvent::MouseUp && ge.button == 1) mouseLeftDown = false;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
        {
            float mx, my;
            SDL_GetMouseState(&mx, &my);
            ge.type = GuiEvent::MouseWheel;
            ge.wheel = event.wheel.y > 0 ? 1 : (event.wheel.y < 0 ? -1 : 0);
            mouseToPicture(mx, my, &ge.x, &ge.y);
            gui.handle(ge, now);
            break;
        }
        case SDL_EVENT_JOYSTICK_ADDED:
        case SDL_EVENT_JOYSTICK_REMOVED:
            inputConfig.openJoysticks();
            break;
#else
        case SDL_MOUSEMOTION:
            ge.type = GuiEvent::MouseMove;
            mouseToPicture((float)event.motion.x, (float)event.motion.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            gui.handle(ge, now);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            ge.type = event.type == SDL_MOUSEBUTTONDOWN ? GuiEvent::MouseDown : GuiEvent::MouseUp;
            ge.button = event.button.button;
            mouseToPicture((float)event.button.x, (float)event.button.y, &ge.x, &ge.y);
            mouseX = ge.x; mouseY = ge.y;
            if (!gui.handle(ge, now)) zapperButton(ge);
            else if (ge.type == GuiEvent::MouseUp && ge.button == 1) mouseLeftDown = false;
            break;
        case SDL_MOUSEWHEEL:
            ge.type = GuiEvent::MouseWheel;
            ge.wheel = event.wheel.y > 0 ? 1 : (event.wheel.y < 0 ? -1 : 0);
            ge.x = -1;   // keep the last position
            gui.handle(ge, now);
            break;
        case SDL_JOYDEVICEADDED:
        case SDL_JOYDEVICEREMOVED:
            inputConfig.openJoysticks();
            break;
#endif
        case SDL_JOYBUTTONDOWN:
            // "Press button" in the Input dialog
            if (gui.active())
            {
                ge.type = GuiEvent::JoyButton;
                ge.joystick = inputConfig.joystickIndexFromID(event.jbutton.which);
                ge.button = event.jbutton.button;
                if (ge.joystick >= 0) gui.handle(ge, now);
            }
            break;
        default:
            break;
        }
    }

    void pumpEvents()
    {
        uint32_t now = SDL_GetTicks();
        SDL_Event e;
        while (SDL_PollEvent(&e)) handleEvent(e, now);
    }

    // Leave the game code if a menu choice asked for it
    void checkRequests()
    {
        if (quitRequested) throw Engine::Quit{};
        if (resetRequested) { resetRequested = false; throw Engine::Reset{}; }
    }

    // ---- drawing
    void present()
    {
        uint32_t now = SDL_GetTicks();
        gui.setPausedLabel(isPaused && !gui.active());
        bool aiming = zapperActive() && !gui.active() && mouseX >= 0;
        bool overlay = gui.visible(now) || aiming;
#ifdef __DJGPP__
        const uint16_t* fb = engine.frameBuffer565();
        if (overlay)
        {
            int y0 = 0, y1 = 240;
            dos_visible_lines(240, &y0, &y1);
            std::memcpy(guiBuffer, fb, sizeof(guiBuffer));
            drawCrosshair(guiBuffer);
            gui.draw(guiBuffer, 256, 240, y0, y1, now);
            fb = guiBuffer;
        }
        dos_present(window, fb, 256, 240);
#else
        const uint32_t* fb = engine.frameBuffer();
        if (overlay)
        {
            for (int p = 0; p < 256 * 240; p++)
            {
                uint32_t c = fb[p];
                guiBuffer[p] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
            }
            drawCrosshair(guiBuffer);
            gui.draw(guiBuffer, 256, 240, 0, 240, now);
            SDL_UpdateTexture(texture565, nullptr, guiBuffer, 256 * sizeof(uint16_t));
        }
        else
            SDL_UpdateTexture(texture, nullptr, fb, 256 * sizeof(uint32_t));
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, overlay ? texture565 : texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
#endif
    }

    // Player p's buttons in the engine's bit order (A B Select Start Up Down Left Right)
    uint8_t buttons(int p)
    {
        bool on[NES_BUTTONS];
        inputConfig.read(p, SDL_GetKeyboardState(nullptr), on);
        uint8_t b = 0;
        for (int k = 0; k < NES_BUTTONS; k++)
            if (on[k]) b |= (uint8_t)(0x80 >> k);
        return b;
    }
};
} // namespace

int main(int argc, char** argv)
{
#ifdef __DJGPP__
    setvbuf(stdout, NULL, _IONBF, 0);
    _crt0_startup_flags |= _CRT0_FLAG_PRESERVE_FILENAME_CASE;
#endif

    int scale = 3;
    bool scaleGiven = false;
    bool mute = false;
    unsigned long long headlessFrames = 0;
    const char* headlessOut = nullptr;
    const char* romPath = nullptr;
    std::vector<Press> presses;
    for (int k = 1; k < argc; k++)
    {
        std::string arg = argv[k];
        if (arg == "--scale" && k + 1 < argc) { scale = std::atoi(argv[++k]); scaleGiven = true; }
        else if (arg == "--mute") mute = true;
        else if (arg == "--rom" && k + 1 < argc) romPath = argv[++k];
        else if (arg == "--headless" && k + 2 < argc) { headlessFrames = std::strtoull(argv[++k], nullptr, 10); headlessOut = argv[++k]; }
        else if (arg == "--press" && k + 1 < argc)
        {
            std::string p = argv[++k];
            unsigned long long f1 = 0, f2 = 0;
            size_t colon = p.find(':');
            if (colon != std::string::npos && std::sscanf(p.c_str(), "%llu-%llu", &f1, &f2) == 2)
                presses.push_back({f1, f2, parseButtons(p.substr(colon + 1))});
        }
        else if (arg == "--help" || arg == "-h")
        {
            std::printf("%s [--scale N] [--mute] [--rom file.nes]\n"
                        "%s --headless FRAMES out.ppm [--press F1-F2:START+A ...]\n", argv[0], argv[0]);
            return 0;
        }
    }

    std::vector<uint8_t> rom = romPath ? readFile(romPath)
                                       : std::vector<uint8_t>(kEmbeddedRom, kEmbeddedRom + kEmbeddedRomSize);
    // On the heap: the engine's frame buffers are far bigger than DJGPP's
    // default 256 KB stack
    std::unique_ptr<Engine> enginePtr(new Engine(rom));
    Engine& engine = *enginePtr;

    if (headlessOut)
        return runHeadless(engine, headlessFrames, headlessOut, presses);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_JOYSTICK) < 0)
    {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    std::unique_ptr<FrontEnd> fePtr(new FrontEnd(engine, configPath(argv[0])));
    FrontEnd& fe = *fePtr;

#ifdef __DJGPP__
    (void)scale;
    std::string mode = fe.settings.getString("video", "dos_mode", "");
    fe.window = dos_create_window(kGameTitle, mode.empty() ? nullptr : mode.c_str());
    if (!fe.window) { std::printf("no video mode: %s\n", SDL_GetError()); return 1; }
    engine.useRgb565(true);   // the PPU draws the DOS screen format directly
#else
    if (!scaleGiven) fe.windowScale = fe.settings.getInt("video", "window_scale", 3);
    else fe.windowScale = scale;
    if (fe.windowScale < 1 || fe.windowScale > 4) fe.windowScale = 3;
    fe.window = SDL_CreateWindow(kGameTitle, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                 256 * fe.windowScale, 240 * fe.windowScale, SDL_WINDOW_RESIZABLE);
    fe.renderer = SDL_CreateRenderer(fe.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(fe.renderer, 256, 240);
    fe.texture = SDL_CreateTexture(fe.renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, 256, 240);
    fe.texture565 = SDL_CreateTexture(fe.renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, 256, 240);
    if (fe.settings.getInt("video", "fullscreen", 0)) fe.setVideoMode(4);
#endif

    bool audioOn = false;
    if (!mute)
    {
        SDL_AudioSpec want;
        std::memset(&want, 0, sizeof(want));
        want.freq = SAMPLE_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 1;
        want.samples = 1024;
        want.callback = audioCallback;
        audioOn = SDL_OpenAudio(&want, nullptr) == 0;
        if (audioOn) SDL_PauseAudio(0);
        else std::printf("no sound: %s\n", SDL_GetError());
    }

    SDL_JoystickEventState(SDL_ENABLE);
    fe.inputConfig.openJoysticks();

    const double frequency = (double)SDL_GetPerformanceFrequency();
    const double frameSeconds = 1.0 / 60.0988;
    double nextFrame = SDL_GetPerformanceCounter() / frequency;

    engine.onFrame = [&]() {
        fe.pumpEvents();
        fe.checkRequests();

        // Menus open or paused: the game waits here (inside its frame)
        if (fe.gui.active() || fe.isPaused)
        {
            while (fe.gui.active() || fe.isPaused)
            {
                fe.updateZapper(false);
                fe.present();
                SDL_Delay(16);
                fe.pumpEvents();
                fe.checkRequests();
            }
            nextFrame = SDL_GetPerformanceCounter() / frequency;
        }

        engine.setButtons(0, fe.buttons(0));
        engine.setButtons(1, fe.buttons(1));
        fe.updateZapper(true);
        fe.present();
        pushAudio(engine.audio(), audioOn);

        // Pace to 60.1 Hz
        nextFrame += frameSeconds;
        double now = SDL_GetPerformanceCounter() / frequency;
        if (nextFrame > now) SDL_Delay((Uint32)((nextFrame - now) * 1000.0));
        else if (now - nextFrame > frameSeconds * 5) nextFrame = now;
    };

    try { engine.run(); } catch (const Engine::Quit&) {}

    fe.inputConfig.closeJoysticks();
    if (audioOn) SDL_CloseAudio();
#ifndef __DJGPP__
    SDL_DestroyTexture(fe.texture565);
    SDL_DestroyTexture(fe.texture);
    SDL_DestroyRenderer(fe.renderer);
#endif
    SDL_DestroyWindow(fe.window);
    SDL_Quit();
    return 0;
}
