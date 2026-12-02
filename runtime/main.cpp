// nes2cpp runtime host.
//
// Desktop: SDL2 window + renderer.
// MS-DOS (DJGPP): SDL3's DOS port through WarpNES's SDL2 compat header; the
// frame goes straight to the VESA/VGA screen via DOSVideo.cpp.
//
//   GAME [--scale N] [--mute]
//   GAME --headless FRAMES out.ppm [--press F1-F2:BUTTONS ...]
//   GAME --rom other.nes ...      (use a ROM file instead of the embedded one)

#include <SDL2/SDL.h>
#ifdef __DJGPP__
#include <SDL3/SDL_main.h>
#include <crt0.h>
#include "DOSVideo.hpp"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "Engine.hpp"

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

int main(int argc, char** argv)
{
#ifdef __DJGPP__
    setvbuf(stdout, NULL, _IONBF, 0);
    _crt0_startup_flags |= _CRT0_FLAG_PRESERVE_FILENAME_CASE;
#endif

    int scale = 3;
    bool mute = false;
    unsigned long long headlessFrames = 0;
    const char* headlessOut = nullptr;
    const char* romPath = nullptr;
    std::vector<Press> presses;
    for (int k = 1; k < argc; k++)
    {
        std::string arg = argv[k];
        if (arg == "--scale" && k + 1 < argc) scale = std::atoi(argv[++k]);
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
    Engine engine(rom);

    if (headlessOut)
        return runHeadless(engine, headlessFrames, headlessOut, presses);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0)
    {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

#ifdef __DJGPP__
    (void)scale;
    SDL_Window* window = dos_create_window(kGameTitle, nullptr);
    if (!window) { std::printf("no video mode: %s\n", SDL_GetError()); return 1; }
    static uint16_t frame565[256 * 240];
#else
    SDL_Window* window = SDL_CreateWindow(kGameTitle, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          256 * scale, 240 * scale, SDL_WINDOW_RESIZABLE);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(renderer, 256, 240);
    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                             SDL_TEXTUREACCESS_STREAMING, 256, 240);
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

    SDL_GameController* pad = nullptr;
    for (int k = 0; k < SDL_NumJoysticks() && !pad; k++)
        if (SDL_IsGameController(k)) pad = SDL_GameControllerOpen(k);

    const double frequency = (double)SDL_GetPerformanceFrequency();
    const double frameSeconds = 1.0 / 60.0988;
    double nextFrame = SDL_GetPerformanceCounter() / frequency;

    engine.onFrame = [&]() {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == SDL_QUIT) throw Engine::Quit{};

        const Uint8* k = SDL_GetKeyboardState(nullptr);
        if (k[SDL_SCANCODE_ESCAPE]) throw Engine::Quit{};
        uint8_t b = 0;
        if (k[SDL_SCANCODE_X]) b |= BTN_A;
        if (k[SDL_SCANCODE_Z]) b |= BTN_B;
        if (k[SDL_SCANCODE_RSHIFT] || k[SDL_SCANCODE_BACKSPACE]) b |= BTN_SELECT;
        if (k[SDL_SCANCODE_RETURN]) b |= BTN_START;
        if (k[SDL_SCANCODE_UP]) b |= BTN_UP;
        if (k[SDL_SCANCODE_DOWN]) b |= BTN_DOWN;
        if (k[SDL_SCANCODE_LEFT]) b |= BTN_LEFT;
        if (k[SDL_SCANCODE_RIGHT]) b |= BTN_RIGHT;
        if (pad)
        {
            auto btn = [&](SDL_GameControllerButton c) { return SDL_GameControllerGetButton(pad, c) != 0; };
            if (btn(SDL_CONTROLLER_BUTTON_A)) b |= BTN_A;
            if (btn(SDL_CONTROLLER_BUTTON_B) || btn(SDL_CONTROLLER_BUTTON_X)) b |= BTN_B;
            if (btn(SDL_CONTROLLER_BUTTON_BACK)) b |= BTN_SELECT;
            if (btn(SDL_CONTROLLER_BUTTON_START)) b |= BTN_START;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_UP)) b |= BTN_UP;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) b |= BTN_DOWN;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) b |= BTN_LEFT;
            if (btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) b |= BTN_RIGHT;
        }
        engine.setButtons(0, b);

        const uint32_t* fb = engine.frameBuffer();
#ifdef __DJGPP__
        for (int p = 0; p < 256 * 240; p++)
        {
            uint32_t c = fb[p];
            frame565[p] = (uint16_t)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
        }
        dos_present(window, frame565, 256, 240);
#else
        SDL_UpdateTexture(texture, nullptr, fb, 256 * sizeof(uint32_t));
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
#endif

        pushAudio(engine.audio(), audioOn);

        // Pace to 60.1 Hz
        nextFrame += frameSeconds;
        double now = SDL_GetPerformanceCounter() / frequency;
        if (nextFrame > now) SDL_Delay((Uint32)((nextFrame - now) * 1000.0));
        else if (now - nextFrame > frameSeconds * 5) nextFrame = now;
    };

    try { engine.run(); } catch (const Engine::Quit&) {}

    if (pad) SDL_GameControllerClose(pad);
    if (audioOn) SDL_CloseAudio();
#ifndef __DJGPP__
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
#endif
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
