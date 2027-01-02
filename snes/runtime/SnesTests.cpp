// snes2cpp's test runs: a converted SNES game (gen/SnesBank*.cpp, the ROM
// built in) on SnesEngine with no window or sound. The program's window,
// menus and the rest are nes2cpp's front end (runtime/main.cpp built with
// SNES2CPP, see SnesHost.hpp), which comes here for --headless:
//
//   game --headless N [--shot F file.png] [--hash] [--hash-every] [--press F:D:BUTTONS] [--stats]
//        [--interpret] [--state-check F] [--frame-skip N] [--cpu-turbo N]
//
// --interpret runs every instruction on the interpreter (WarpSNES's 65C816),
// none of the translation: the two must play the same, frame for frame.
// --headless runs N frames; --press holds buttons (letters of A B X Y L R,
// E = Select, S = Start, ^ v < > the D-pad) from frame F for D frames.
// --state-check F saves a state after frame F, runs 60 frames, loads the
// state, runs them again and says whether the pictures came out the same.
// --frame-skip N draws only every (N+1)th frame, as the front end's frame
// skip does: the game must run the same (the frames drawn are the same).
// --cpu-turbo N runs it with the CPU turbo (2 or 3; Game > CPU Turbo).
// The code the run interpreted goes to the code record like a played one's.
#include "SnesEngine.hpp"
#include "SnesGen.hpp"
#include "SnesHost.hpp"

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
extern const SnesEngine::RamNative kSnesRam;
extern const SNESSA1::CodeFn kSnesSa1Banks[256];
extern const char kGameTitle[];
extern const char kRomSha256[];
extern const unsigned long kEmbeddedRomSize;
#ifndef SNES2CPP_STANDALONE
extern const unsigned char kEmbeddedRom[];
#endif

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



static void writeCodeRecord(const std::string& path, SnesEngine& engine)
{
    if (path.empty() || !(engine.codeRecordChanged || engine.cartridge().sa1Chip().codeRecordChanged)) return;
    CodeLog log(path, false);
    log.attach(&engine);
    log.save();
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
    const SNESSA1& sa1 = engine.cartridge().sa1Chip();
    if (engine.cartridge().chip() == SNESCartridge::SA1) {
        uint64_t sall = sa1.interpretedSteps + sa1.nativeSteps;
        printf("SA-1: code record: %zu ROM entry point(s) ran interpreted\n", sa1.codeRecord.size());
#ifdef SNES2CPP_STATS
        printf("SA-1 executed: %llu instructions, %llu translated (%.2f%%), %llu interpreted\n",
               (unsigned long long)sall, (unsigned long long)sa1.nativeSteps,
               sall ? 100.0 * sa1.nativeSteps / sall : 0.0, (unsigned long long)sa1.interpretedSteps);
#else
        (void)sall;
        printf("SA-1 executed: %llu instructions interpreted\n", (unsigned long long)sa1.interpretedSteps);
#endif
    }
    if (seconds > 0)
        printf("%d frames in %.0f ms: %.2f ms a frame\n", frames, seconds * 1000, seconds * 1000 / frames);
}

// ---------------------------------------------------------------- headless

static int runHeadless(SnesEngine& engine, int frames, const std::vector<std::pair<int, std::string>>& shots,
                       const std::vector<Press>& presses, bool hash, bool hashEvery, bool stats,
                       const std::string& tracePath, int stateCheck, int frameSkip)
{
    engine.setAudioFormat(32000, true);
    std::vector<uint8_t> audio(4096);
    auto t0 = std::chrono::steady_clock::now();
    for (int f = 1; f <= frames; f++) {
        bool held[B_COUNT] = {};
        pressesAt(presses, f, held);
        setPad(engine.pad(0), held);
        engine.setSkipDraw(frameSkip > 0 && f % (frameSkip + 1) != 0);
        engine.runFrame();
        if (engine.stopped()) {
            printf("stopped during frame %d: %s\n", f, engine.stopReason.c_str());
            writeCodeRecord(tracePath, engine);
            return 1;
        }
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

int snesHeadlessMain(int argc, char** argv)
{
    int headless = -1, stateCheck = -1, frameSkip = 0, cpuTurbo = 1;
    bool interpret = false, hash = false, hashEvery = false, stats = false;
    std::vector<std::pair<int, std::string>> shots;
    std::vector<Press> presses;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--mute") continue;
        else if (a == "--interpret") interpret = true;
        else if (a == "--headless" && i + 1 < argc) headless = atoi(argv[++i]);
        else if (a == "--shot" && i + 2 < argc) { int f = atoi(argv[++i]); shots.push_back({ f, argv[++i] }); }
        else if (a == "--hash") hash = true;
        else if (a == "--hash-every") hashEvery = true;
        else if (a == "--stats") stats = true;
        else if (a == "--state-check" && i + 1 < argc) stateCheck = atoi(argv[++i]);
        else if (a == "--frame-skip" && i + 1 < argc) frameSkip = atoi(argv[++i]);
        else if (a == "--cpu-turbo" && i + 1 < argc) cpuTurbo = atoi(argv[++i]);
        else if (a == "--press" && i + 1 < argc) {
            Press p; char b[64] = {};
            if (sscanf(argv[++i], "%d:%d:%63s", &p.from, &p.len, b) == 3) { p.buttons = b; presses.push_back(p); }
        } else {
            fprintf(stderr, "usage: %s --headless FRAMES [--shot F file.png] [--hash] [--hash-every] "
                            "[--press F:D:BUTTONS] [--stats] [--interpret] [--state-check F] [--frame-skip N] [--cpu-turbo N]\n", argv[0]);
            return 2;
        }
    }
    SnesEngine engine;
#ifdef SNES2CPP_STANDALONE
    std::vector<uint8_t> romImage;
    snesStandaloneRom(&romImage, nullptr);
    if (!engine.load(romImage.data(), romImage.size())) { fprintf(stderr, "the built-in ROM didn't load\n"); return 1; }
    snesStandaloneRom(nullptr, &engine.cartridge().present);
#else
    if (!engine.load(kEmbeddedRom, kEmbeddedRomSize)) { fprintf(stderr, "the built-in ROM didn't load\n"); return 1; }
#endif
    engine.setSa1Native(kSnesSa1Banks);
    engine.setNative(interpret ? nullptr : kSnesBanks);
    engine.trackTiles = interpret;
    engine.setRamNative(&kSnesRam);
    engine.setCpuTurbo(cpuTurbo);
#ifdef SNES2CPP_STANDALONE
    if (interpret) { fprintf(stderr, "a standalone build has no interpreter: --interpret isn't there\n"); return 2; }
    engine.setNoInterpreter(true);
#endif
    std::string dir = dataDirectory(), name = programName(argv[0]);
    std::string tracePath = dir.empty() ? std::string() : dir + name + ".trace";
    return runHeadless(engine, stateCheck >= 0 ? stateCheck : std::max(0, headless), shots, presses, hash, hashEvery,
                       stats, tracePath, stateCheck, frameSkip);
}
