// snes2cpp's program: a converted SNES game (gen/SnesBank*.cpp, the ROM
// built in) on SnesEngine, with an SDL2 window, sound and controllers.
//
//   game [--scale N] [--fullscreen] [--mute] [--no-resume] [--interpret]
//   game --headless N [--shot F file.png] [--hash] [--press F:D:BUTTONS] [--stats] [--interpret]
//        [--state-check F]
//
// --interpret runs every instruction on the interpreter (WarpSNES's 65C816),
// none of the translation: the two must play the same, frame for frame.
// --headless runs N frames with no window or sound; --press holds buttons
// (letters of A B X Y L R, E = Select, S = Start, ^ v < > the D-pad) from frame F for D frames.
// --state-check F saves a state after frame F, runs 60 frames, loads the
// state, runs them again and says whether the pictures came out the same.
//
// Keys: arrows, X = A, Z = B, S = X, A = Y, Q = L, W = R, Enter = Start,
// Right Shift = Select. Esc quits (and saves where you are; the next start
// goes on from there), P pauses, F5-F8 save the state to slot 1-4,
// Ctrl+F5-F8 load it, Ctrl+R resets, Tab fast-forwards, F11 toggles full
// screen. Game controllers work as SNES pads (the button at the bottom is B).
//
// Files ($XDG_CONFIG_HOME/nes2cpp or ~/.config/nes2cpp, %APPDATA%\nes2cpp on
// Windows): <program>.srm (battery RAM), <program>0.sav - <program>4.sav
// (states; 0 is the one quitting saves), <program>.trace (ROM code that ran
// interpreted: the next build translates it).
#include "SnesEngine.hpp"
#include "SnesGen.hpp"

#ifndef SNES2CPP_NO_SDL
#include <SDL2/SDL.h>
#endif
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif

extern const SnesEngine::BankFn kSnesBanks[256];
extern const unsigned long kSnesTranslated;
extern const char kGameTitle[];
extern const char kRomSha256[];
extern const unsigned long kEmbeddedRomSize;
extern const unsigned char kEmbeddedRom[];

// ---------------------------------------------------------------- files

static std::string programName(const char* argv0)
{
    std::string p = argv0 && *argv0 ? argv0 : "game";
    size_t slash = p.find_last_of("/\\");
    if (slash != std::string::npos) p = p.substr(slash + 1);
    if (p.size() > 4) {
        std::string ext = p.substr(p.size() - 4);
        for (char& c : ext) c = (char)tolower((unsigned char)c);
        if (ext == ".exe") p = p.substr(0, p.size() - 4);
    }
    return p.empty() ? "game" : p;
}

static bool makeDir(const std::string& path)
{
#ifdef _WIN32
    return _mkdir(path.c_str()) == 0 || errno == EEXIST;
#else
    return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
#endif
}

// The same place as nes2cpp's games (runtime/main.cpp's dataDirectory)
static std::string dataDirectory()
{
    std::string base;
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    const char* home = std::getenv("HOME");
    if (xdg && *xdg) base = xdg;
    else if (home && *home) base = std::string(home) + "/.config";
#ifdef _WIN32
    else if (const char* appData = std::getenv("APPDATA")) base = appData;
#endif
    if (base.empty()) return std::string();
    makeDir(base);
    std::string dir = base + "/nes2cpp";
    if (!makeDir(dir)) return std::string();
    return dir + "/";
}

static bool readFile(const std::string& path, std::vector<uint8_t>& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

static bool writeFile(const std::string& path, const std::vector<uint8_t>& data)
{
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f) return false;
        f.write((const char*)data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    std::remove(path.c_str());
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// The code record: "BBAAAA S" per line (S: mx mX Mx MX E), what the
// converter reads with --trace. Lines already in the file are kept.
static const char* const kStateNames[5] = { "mx", "mX", "Mx", "MX", "E" };

static void writeCodeRecord(const std::string& path, SnesEngine& engine)
{
    if (!engine.codeRecordChanged || path.empty()) return;
    std::set<uint32_t> all = engine.codeRecord;
    std::ifstream in(path);
    std::string line;
    bool sameRom = true;
    while (std::getline(in, line)) {
        if (line.rfind("# rom sha256 ", 0) == 0) { sameRom = line.substr(13, 64) == kRomSha256; continue; }
        if (line.empty() || line[0] == '#' || !sameRom) continue;
        unsigned addr = 0;
        char st[4] = {};
        if (sscanf(line.c_str(), "%x %3s", &addr, st) != 2) continue;
        for (int s = 0; s < 5; s++)
            if (!strcmp(st, kStateNames[s])) all.insert((addr << 3) | s);
    }
    in.close();
    std::string text = "# snes2cpp code record: ROM code the game ran interpreted (no translation yet)\n";
    text += std::string("# rom sha256 ") + kRomSha256 + "\n";
    char buf[32];
    for (uint32_t k : all) {
        snprintf(buf, sizeof buf, "%06X %s\n", k >> 3, kStateNames[k & 7]);
        text += buf;
    }
    if (writeFile(path, std::vector<uint8_t>(text.begin(), text.end()))) engine.codeRecordChanged = false;
}

// ---------------------------------------------------------------- pictures (headless)

static uint32_t crcTable[256];
static uint32_t crc32(const uint8_t* p, size_t n, uint32_t c = 0xFFFFFFFF)
{
    for (size_t i = 0; i < n; i++) c = crcTable[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c;
}
static void put32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x);
}
static void pngChunk(FILE* f, const char* type, const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> b;
    put32(b, (uint32_t)data.size());
    b.insert(b.end(), type, type + 4);
    b.insert(b.end(), data.begin(), data.end());
    put32(b, crc32(b.data() + 4, b.size() - 4) ^ 0xFFFFFFFF);
    fwrite(b.data(), 1, b.size(), f);
}
// RGB565 to an uncompressed PNG (as WarpNES's tools/snes-run)
static bool savePNG(const char* path, const uint16_t* px, int w, int h)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
        crcTable[n] = c;
    }
    std::vector<uint8_t> raw;
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        for (int x = 0; x < w; x++) {
            uint16_t c = px[y * w + x];
            int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            raw.push_back((uint8_t)((r << 3) | (r >> 2)));
            raw.push_back((uint8_t)((g << 2) | (g >> 4)));
            raw.push_back((uint8_t)((b << 3) | (b >> 2)));
        }
    }
    std::vector<uint8_t> z = { 0x78, 0x01 };
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);
        z.push_back(n & 0xFF); z.push_back(n >> 8);
        z.push_back(~n & 0xFF); z.push_back((~n >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    }
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    put32(z, (b << 16) | a);
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    std::vector<uint8_t> ihdr;
    put32(ihdr, w); put32(ihdr, h);
    ihdr.push_back(8); ihdr.push_back(2); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pngChunk(f, "IHDR", ihdr);
    pngChunk(f, "IDAT", z);
    pngChunk(f, "IEND", {});
    fclose(f);
    return true;
}

// FNV-1a of the picture (the hash WarpNES's tools/snes-run -h prints)
static uint32_t fnv(const uint16_t* p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i] & 0xFF; h *= 16777619u; h ^= p[i] >> 8; h *= 16777619u; }
    return h;
}

// ---------------------------------------------------------------- input

// SNESPad::setButtonState's order: A B Select Start Up Down Left Right X Y L R
enum { B_A, B_B, B_SELECT, B_START, B_UP, B_DOWN, B_LEFT, B_RIGHT, B_X, B_Y, B_L, B_R, B_COUNT };

static void setPad(SNESPad& pad, const bool held[B_COUNT])
{
    for (int b = 0; b < B_COUNT; b++) pad.setButtonState(PLAYER_1, (ControllerButton)b, held[b]);
}

struct Press { int from, len; std::string buttons; };

static void pressesAt(const std::vector<Press>& presses, int f, bool held[B_COUNT])
{
    for (const Press& p : presses) {
        if (f < p.from || f >= p.from + p.len) continue;
        for (char c : p.buttons) {
            static const char keys[] = "ABES^v<>XYLR";   // the B_ order
            const char* k = strchr(keys, c);
            if (k && *k) held[k - keys] = true;
        }
    }
}

static void printStats(const SnesEngine& engine, double seconds, int frames)
{
    uint64_t interp = engine.interpretedSteps, native = engine.nativeSteps;
    printf("translated: %lu instructions in the program; code record: %zu ROM entry point(s) ran interpreted\n",
           kSnesTranslated, engine.codeRecord.size());
#ifdef SNES2CPP_STATS
    uint64_t all = interp + native;
    printf("executed: %llu instructions, %llu translated (%.2f%%), %llu interpreted (%llu of them in RAM)\n",
           (unsigned long long)all, (unsigned long long)native, all ? 100.0 * native / all : 0.0,
           (unsigned long long)interp, (unsigned long long)engine.ramSteps);
#else
    (void)native;
    printf("executed: %llu instructions interpreted (%llu of them in RAM); translated ones are counted "
           "in builds with -DSNES2CPP_STATS\n", (unsigned long long)interp, (unsigned long long)engine.ramSteps);
#endif
    if (seconds > 0)
        printf("%d frames in %.0f ms: %.2f ms a frame\n", frames, seconds * 1000, seconds * 1000 / frames);
}

// ---------------------------------------------------------------- headless

static int runHeadless(SnesEngine& engine, int frames, const std::vector<std::pair<int, std::string>>& shots,
                       const std::vector<Press>& presses, bool hash, bool hashEvery, bool stats,
                       const std::string& tracePath, int stateCheck)
{
    engine.setAudioFormat(32000, true);
    std::vector<uint8_t> audio(4096);
    auto t0 = std::chrono::steady_clock::now();
    for (int f = 1; f <= frames; f++) {
        bool held[B_COUNT] = {};
        pressesAt(presses, f, held);
        setPad(engine.pad(0), held);
        engine.runFrame();
        engine.audioCallback(audio.data(), (int)audio.size());
        const uint16_t* pic = engine.frameBuffer();
        if (hashEvery) printf("frame %d %08x\n", f, fnv(pic, SnesEngine::SCREEN_W * SnesEngine::SCREEN_H));
        for (const auto& s : shots) {
            if (s.first != f) continue;
            if (!savePNG(s.second.c_str(), pic, SnesEngine::SCREEN_W, SnesEngine::SCREEN_H))
                fprintf(stderr, "couldn't write %s\n", s.second.c_str());
            if (hash) printf("frame %d %08x %s\n", f, fnv(pic, SnesEngine::SCREEN_W * SnesEngine::SCREEN_H), s.second.c_str());
        }
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (stateCheck >= 0) {
        std::vector<uint8_t> st;
        if (!engine.saveState(st)) { printf("state: save failed\n"); return 1; }
        uint32_t h1, h2;
        for (int k = 0; k < 60; k++) { engine.runFrame(); engine.audioCallback(audio.data(), (int)audio.size()); }
        h1 = fnv(engine.frameBuffer(), SnesEngine::SCREEN_W * SnesEngine::SCREEN_H);
        if (!engine.loadState(st)) { printf("state: load failed\n"); return 1; }
        for (int k = 0; k < 60; k++) { engine.runFrame(); engine.audioCallback(audio.data(), (int)audio.size()); }
        h2 = fnv(engine.frameBuffer(), SnesEngine::SCREEN_W * SnesEngine::SCREEN_H);
        printf("state: %zu bytes, 60 frames on %08x, again from the state %08x: %s\n",
               st.size(), h1, h2, h1 == h2 ? "same" : "DIFFERENT");
    }
    if (hash) printf("frame %d %08x (last)\n", frames, fnv(engine.frameBuffer(), SnesEngine::SCREEN_W * SnesEngine::SCREEN_H));
    if (stats) printStats(engine, secs, frames);
    writeCodeRecord(tracePath, engine);
    return 0;
}

// ---------------------------------------------------------------- the window

#ifndef SNES2CPP_NO_SDL
static void audioCallback(void* user, Uint8* stream, int len)
{
    static_cast<SnesEngine*>(user)->audioCallback(stream, len);
}

struct Pads
{
    SDL_GameController* pad[2] = { nullptr, nullptr };
    void open()
    {
        int n = 0;
        for (int i = 0; i < SDL_NumJoysticks() && n < 2; i++)
            if (SDL_IsGameController(i))
                if (SDL_GameController* c = SDL_GameControllerOpen(i)) pad[n++] = c;
    }
    void close()
    {
        for (auto& p : pad) if (p) { SDL_GameControllerClose(p); p = nullptr; }
    }
    void read(int n, bool held[B_COUNT]) const
    {
        SDL_GameController* c = pad[n];
        if (!c) return;
        auto b = [&](SDL_GameControllerButton x) { return SDL_GameControllerGetButton(c, x) != 0; };
        // The SNES layout: B at the bottom, A on the right, Y on the left, X at the top
        held[B_B] |= b(SDL_CONTROLLER_BUTTON_A);
        held[B_A] |= b(SDL_CONTROLLER_BUTTON_B);
        held[B_Y] |= b(SDL_CONTROLLER_BUTTON_X);
        held[B_X] |= b(SDL_CONTROLLER_BUTTON_Y);
        held[B_L] |= b(SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
        held[B_R] |= b(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
        held[B_SELECT] |= b(SDL_CONTROLLER_BUTTON_BACK);
        held[B_START] |= b(SDL_CONTROLLER_BUTTON_START);
        int ax = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
        int ay = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
        held[B_UP] |= b(SDL_CONTROLLER_BUTTON_DPAD_UP) || ay < -16000;
        held[B_DOWN] |= b(SDL_CONTROLLER_BUTTON_DPAD_DOWN) || ay > 16000;
        held[B_LEFT] |= b(SDL_CONTROLLER_BUTTON_DPAD_LEFT) || ax < -16000;
        held[B_RIGHT] |= b(SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || ax > 16000;
    }
};

static int runWindow(SnesEngine& engine, const std::string& dir, const std::string& name, int scale,
                     bool fullscreen, bool mute, bool resume, const std::string& tracePath)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    SDL_Window* window = SDL_CreateWindow(kGameTitle, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          256 * scale, 224 * scale,
                                          SDL_WINDOW_RESIZABLE | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!window) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, 0);
    if (!renderer) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_RenderSetLogicalSize(renderer, 256, 224);
    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING,
                                             SnesEngine::SCREEN_W, SnesEngine::SCREEN_H);

    SDL_AudioDeviceID audio = 0;
    if (!mute) {
        SDL_AudioSpec want{}, have{};
        want.freq = 48000; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024;
        want.callback = audioCallback; want.userdata = &engine;
        audio = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);   // (SDL converts if it must)
        if (audio) { engine.setAudioFormat(have.freq, true); SDL_PauseAudioDevice(audio, 0); }
        else fprintf(stderr, "no sound: %s\n", SDL_GetError());
    }
    Pads pads;
    pads.open();

    std::string sramPath = dir.empty() ? std::string() : dir + name + ".srm";
    auto statePath = [&](int slot) { return dir + name + std::to_string(slot) + ".sav"; };
    SNESCartridge& cart = engine.cartridge();
    std::vector<uint8_t> sramSaved;
    if (cart.sramSize()) {
        std::vector<uint8_t> s;
        if (!sramPath.empty() && readFile(sramPath, s) && s.size() == cart.sramSize())
            memcpy(cart.sramData(), s.data(), s.size());
        sramSaved.assign(cart.sramData(), cart.sramData() + cart.sramSize());
    }
    auto saveSram = [&]() {
        if (!cart.sramSize() || sramPath.empty()) return;
        if (memcmp(sramSaved.data(), cart.sramData(), cart.sramSize()) == 0) return;
        sramSaved.assign(cart.sramData(), cart.sramData() + cart.sramSize());
        writeFile(sramPath, sramSaved);
    };
    std::string toast;
    uint32_t toastUntil = 0;
    auto say = [&](const std::string& s) { toast = s; toastUntil = SDL_GetTicks() + 2000; printf("%s\n", s.c_str()); };
    if (resume && !dir.empty()) {
        std::vector<uint8_t> st;
        if (readFile(statePath(0), st) && engine.loadState(st)) say("Going on from where you left off (Ctrl+R: start over)");
    }

    bool running = true, paused = false, focused = true;
    double fps = cart.pal() ? 50.007 : 60.0988;
    uint64_t freq = SDL_GetPerformanceFrequency(), next = SDL_GetPerformanceCounter();
    uint32_t lastSave = SDL_GetTicks();
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_WINDOWEVENT) {
                if (ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) focused = false;
                else if (ev.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focused = true;
            } else if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_CONTROLLERDEVICEREMOVED) {
                pads.close(); pads.open();
            } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
                SDL_Keycode k = ev.key.keysym.sym;
                bool ctrl = (ev.key.keysym.mod & KMOD_CTRL) != 0;
                if (k == SDLK_ESCAPE) running = false;
                else if (k == SDLK_p) { paused = !paused; say(paused ? "Paused" : "Going on"); }
                else if (k == SDLK_F11) {
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                } else if (k == SDLK_r && ctrl) { engine.reset(); say("Reset"); }
                else if (k >= SDLK_F5 && k <= SDLK_F8 && !dir.empty()) {
                    int slot = 1 + (int)(k - SDLK_F5);
                    std::vector<uint8_t> st;
                    if (ctrl) {
                        if (readFile(statePath(slot), st) && engine.loadState(st)) say("Loaded state " + std::to_string(slot));
                        else say("No state in slot " + std::to_string(slot));
                    } else if (engine.saveState(st) && writeFile(statePath(slot), st)) say("Saved state " + std::to_string(slot));
                }
            }
        }
        bool run = !paused && focused;
        const Uint8* keys = SDL_GetKeyboardState(nullptr);
        if (run) {
            bool held[B_COUNT] = {}, held2[B_COUNT] = {};
            held[B_UP] = keys[SDL_SCANCODE_UP]; held[B_DOWN] = keys[SDL_SCANCODE_DOWN];
            held[B_LEFT] = keys[SDL_SCANCODE_LEFT]; held[B_RIGHT] = keys[SDL_SCANCODE_RIGHT];
            held[B_A] = keys[SDL_SCANCODE_X]; held[B_B] = keys[SDL_SCANCODE_Z];
            held[B_X] = keys[SDL_SCANCODE_S]; held[B_Y] = keys[SDL_SCANCODE_A];
            held[B_L] = keys[SDL_SCANCODE_Q]; held[B_R] = keys[SDL_SCANCODE_W];
            held[B_START] = keys[SDL_SCANCODE_RETURN]; held[B_SELECT] = keys[SDL_SCANCODE_RSHIFT];
            pads.read(0, held);
            pads.read(1, held2);
            setPad(engine.pad(0), held);
            setPad(engine.pad(1), held2);
            engine.runFrame();
        }
        void* pixels; int pitch;
        if (SDL_LockTexture(texture, nullptr, &pixels, &pitch) == 0) {
            const uint16_t* src = engine.frameBuffer();
            for (int y = 0; y < SnesEngine::SCREEN_H; y++)
                memcpy((uint8_t*)pixels + y * pitch, src + y * SnesEngine::SCREEN_W, SnesEngine::SCREEN_W * 2);
            SDL_UnlockTexture(texture);
        }
        SDL_RenderClear(renderer);
        SDL_Rect srcRect = { 0, 8, 256, 224 };
        SDL_RenderCopy(renderer, texture, &srcRect, nullptr);
        SDL_RenderPresent(renderer);
        std::string title = kGameTitle;
        if (!run) title += focused ? "  (paused)" : "  (paused: window in the background)";
        else if (SDL_GetTicks() < toastUntil) title += "  - " + toast;
        if (title != SDL_GetWindowTitle(window)) SDL_SetWindowTitle(window, title.c_str());

        // ~60.1 frames a second (fast-forward: Tab held)
        uint64_t frameTicks = (uint64_t)(freq / fps);
        next += frameTicks;
        uint64_t now = SDL_GetPerformanceCounter();
        if (keys[SDL_SCANCODE_TAB] || !run) next = now;
        else if (now < next) SDL_Delay((uint32_t)((next - now) * 1000 / freq));
        else if (now - next > freq / 4) next = now;   // fell behind: don't race to catch up

        if (SDL_GetTicks() - lastSave > 5000) {
            lastSave = SDL_GetTicks();
            saveSram();
            writeCodeRecord(tracePath, engine);
        }
    }
    saveSram();
    writeCodeRecord(tracePath, engine);
#ifdef SNES2CPP_STATS
    {
        uint64_t all = engine.interpretedSteps + engine.nativeSteps;
        if (all)
            printf("This session: %.2f%% of the instructions ran translated, %llu interpreted (%llu in RAM). "
                   "%zu ROM entry point(s) are in the code record for the next build.\n",
                   100.0 * engine.nativeSteps / all, (unsigned long long)engine.interpretedSteps,
                   (unsigned long long)engine.ramSteps, engine.codeRecord.size());
    }
#endif
    if (!dir.empty()) {
        std::vector<uint8_t> st;
        if (engine.saveState(st)) writeFile(statePath(0), st);
    }
    if (audio) SDL_CloseAudioDevice(audio);
    pads.close();
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
#endif

int main(int argc, char** argv)
{
    int scale = 3, headless = -1, stateCheck = -1;
    bool fullscreen = false, mute = false, resume = true, interpret = false, hash = false, hashEvery = false, stats = false;
    std::vector<std::pair<int, std::string>> shots;
    std::vector<Press> presses;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--scale" && i + 1 < argc) scale = std::max(1, atoi(argv[++i]));
        else if (a == "--fullscreen") fullscreen = true;
        else if (a == "--mute") mute = true;
        else if (a == "--no-resume") resume = false;
        else if (a == "--interpret") interpret = true;
        else if (a == "--headless" && i + 1 < argc) headless = atoi(argv[++i]);
        else if (a == "--shot" && i + 2 < argc) { int f = atoi(argv[++i]); shots.push_back({ f, argv[++i] }); }
        else if (a == "--hash") hash = true;
        else if (a == "--hash-every") hashEvery = true;
        else if (a == "--stats") stats = true;
        else if (a == "--state-check" && i + 1 < argc) stateCheck = atoi(argv[++i]);
        else if (a == "--press" && i + 1 < argc) {
            Press p; char b[64] = {};
            if (sscanf(argv[++i], "%d:%d:%63s", &p.from, &p.len, b) == 3) { p.buttons = b; presses.push_back(p); }
        } else {
            fprintf(stderr, "usage: %s [--scale N] [--fullscreen] [--mute] [--no-resume] [--interpret]\n"
                            "       %s --headless FRAMES [--shot F file.png] [--hash] [--hash-every] "
                            "[--press F:D:BUTTONS] [--stats] [--interpret] [--state-check F]\n", argv[0], argv[0]);
            return 2;
        }
    }
    SnesEngine engine;
    if (!engine.load(kEmbeddedRom, kEmbeddedRomSize)) { fprintf(stderr, "the built-in ROM didn't load\n"); return 1; }
    engine.setNative(interpret ? nullptr : kSnesBanks);
    std::string dir = dataDirectory(), name = programName(argv[0]);
    std::string tracePath = dir.empty() ? std::string() : dir + name + ".trace";
    if (headless >= 0)
        return runHeadless(engine, stateCheck >= 0 ? stateCheck : headless, shots, presses, hash, hashEvery,
                           stats, tracePath, stateCheck);
#ifdef SNES2CPP_NO_SDL
    fprintf(stderr, "this build has no window: use --headless\n");
    return 2;
#else
    return runWindow(engine, dir, name, scale, fullscreen, mute, resume && headless < 0, tracePath);
#endif
}
