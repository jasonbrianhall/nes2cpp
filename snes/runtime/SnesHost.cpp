// SNES games in nes2cpp's front end: see SnesHost.hpp
#include "SnesHost.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

extern const char kRomSha256[];
extern const SNESSA1::CodeFn kSnesSa1Banks[256];

SnesHostEngine::SnesHostEngine(const uint8_t* rom, size_t size, const SnesEngine::BankFn* b,
                               const SnesEngine::RamNative* ram, int sampleRate)
    : banks(b), frame32(SnesEngine::SCREEN_W * SnesEngine::SCREEN_H, 0xff000000u)
{
    if (!core.load(rom, size)) stopReason = "the built-in ROM didn't load";
    core.setSa1Native(kSnesSa1Banks);
    core.setNative(banks);
    core.setRamNative(ram);
#ifdef SNES2CPP_STANDALONE
    core.setNoInterpreter(true);
#endif
    core.setAudioFormat(sampleRate, true);
#ifdef SNES2CPP_STANDALONE
    snesStandaloneRom(nullptr, &core.cartridge().present);
#endif
}

#ifdef SNES2CPP_STANDALONE
// A standalone build has the ROM's header and the data the game read in
// earlier sessions (D lines of the code record), as pieces: kRomPieces holds
// (offset, length) pairs, their bytes one after the other in kRomPieceData
extern const unsigned long kEmbeddedRomSize;
extern const unsigned long kRomPieceCount;
extern const unsigned long kRomPieces[];
extern const unsigned char kRomPieceData[];

void snesStandaloneRom(std::vector<uint8_t>* rom, std::vector<uint8_t>* present)
{
    if (rom) rom->assign(kEmbeddedRomSize, 0);
    if (present) present->assign((kEmbeddedRomSize + 7) / 8, 0);
    const unsigned char* d = kRomPieceData;
    for (unsigned long i = 0; i < kRomPieceCount; i++) {
        unsigned long at = kRomPieces[2 * i], n = kRomPieces[2 * i + 1];
        for (unsigned long k = 0; k < n; k++) {
            if (rom) (*rom)[at + k] = d[k];
            if (present) (*present)[(at + k) >> 3] |= (uint8_t)(1 << ((at + k) & 7));
        }
        d += n;
    }
}
#endif

void SnesHostEngine::setButtons(int pad, uint16_t buttons)
{
    SNESPad& p = core.pad(pad & 3);
    for (int k = 0; k < 12; k++)
        p.setButtonState(Player(pad), (ControllerButton)k, (buttons & (0x8000 >> k)) != 0);
}

void SnesHostEngine::convertFrame() const
{
    frame32Stale = false;
    const uint16_t* src = core.frameBuffer();
    for (size_t i = 0; i < frame32.size(); i++) {
        uint16_t p = src[i];
        uint32_t r = (p >> 11) & 0x1f, g = (p >> 5) & 0x3f, b = p & 0x1f;
        frame32[i] = 0xff000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
    }
}

void SnesHostEngine::run()
{
    if (codeLog) codeLog->attach(&core);
    if (!stopReason.empty()) return;
    for (;;) {
        try {
            core.runFrame();
            if (core.stopped()) {
                stopReason = core.stopReason;
                return;
            }
            if (!core.skippingDraw()) frame32Stale = true;
            core.takeAudio(sound);
            if (saveAsked) {
                saveAsked = false;
                saved = core.saveState(savedState);
            }
            if (onFrame) onFrame();
        } catch (const Reset&) {
            core.reset();
            saveAsked = saved = false;
        } catch (const Loaded&) {
        }
    }
}

bool SnesHostEngine::takeSavedState(std::vector<uint8_t>& out)
{
    if (!saved) return false;
    saved = false;
    out.swap(savedState);
    savedState.clear();
    return true;
}

bool SnesHostEngine::loadState(const std::vector<uint8_t>& data, std::string& error)
{
    if (!core.loadState(data)) {
        error = "not a save state of this game (or from another version of it)";
        return false;
    }
    saveAsked = saved = false;
    throw Loaded{};
}

// ---------------------------------------------------------------- code record
// "BBAAAA STATE" per line (STATE: mx mX Mx MX E), what snes2cpp.py reads
// with --trace; lines already in the file are kept.

static const char* const kStateNames[5] = { "mx", "mX", "Mx", "MX", "E" };

void CodeLog::attach(SnesEngine* e) { engine = e; }
bool CodeLog::hasChanges() const
{
    return engine && (engine->codeRecordChanged || engine->cartridge().dataMarksNew ||
                      engine->cartridge().sa1Chip().codeRecordChanged);
}
size_t CodeLog::added() const
{
    return engine ? engine->codeRecord.size() + engine->cartridge().sa1Chip().codeRecord.size() : 0;
}
size_t CodeLog::ramAdded() const { return engine ? engine->ramRecord.size() : 0; }

void CodeLog::save()
{
    if (!engine || path.empty()) return;
    std::set<uint32_t> all = engine->codeRecord;
    std::set<uint32_t> sa1 = engine->cartridge().sa1Chip().codeRecord;   // ("A" lines: the SA-1's code)
    std::set<std::string> ram;
    for (const auto& r : engine->ramRecord) ram.insert(r.second);
    // ("T CHR BPP PIXELS": background tiles make trace saw, for make tbl)
    std::map<uint32_t, std::vector<std::string>> tiles = engine->tileRecord;
    auto addTile = [&](uint32_t k, const std::string& pic) {
        std::vector<std::string>& v = tiles[k];
        if (v.size() < 4 && std::find(v.begin(), v.end(), pic) == v.end()) v.push_back(pic);
    };
    // ROM data the game read: "D START-END" lines (ROM offsets, hex, END included)
    SNESCartridge& cart = engine->cartridge();
    std::vector<uint8_t> data = cart.dataMarks;
    data.resize((cart.romSize() + 7) / 8);
    std::ifstream in(path);
    std::string line;
    bool sameRom = true;
    while (std::getline(in, line)) {
        if (line.rfind("# rom sha256 ", 0) == 0) { sameRom = line.substr(13, 64) == (rom.empty() ? kRomSha256 : rom); continue; }
        if (line.empty() || line[0] == '#' || !sameRom) continue;
        if (line[0] == 'R') { ram.insert(line); continue; }
        if (line[0] == 'T' && line.size() > 1 && line[1] == ' ') {
            unsigned chr = 0, bpp = 0;
            char pic[160] = {};
            if (sscanf(line.c_str(), "T %x %u %159s", &chr, &bpp, pic) == 3 && (bpp == 2 || bpp == 4 || bpp == 8))
                addTile((chr & 0x3FF) | (bpp << 10), pic);
            continue;
        }
        if (line[0] == 'A' && line.size() > 1 && line[1] == ' ') {
            unsigned addr = 0;
            char st[4] = {};
            if (sscanf(line.c_str(), "A %x %3s", &addr, st) == 2)
                for (int s = 0; s < 5; s++)
                    if (!strcmp(st, kStateNames[s])) sa1.insert((addr << 3) | s);
            continue;
        }
        if (line[0] == 'D') {
            unsigned from = 0, to = 0;
            if (sscanf(line.c_str(), "D %x-%x", &from, &to) == 2)
                for (unsigned o = from; o <= to && o < cart.romSize(); o++) data[o >> 3] |= (uint8_t)(1 << (o & 7));
            continue;
        }
        unsigned addr = 0;
        char st[4] = {};
        if (sscanf(line.c_str(), "%x %3s", &addr, st) != 2) continue;
        for (int s = 0; s < 5; s++)
            if (!strcmp(st, kStateNames[s])) all.insert((addr << 3) | s);
    }
    in.close();
    std::string text = "# snes2cpp code record: code the game ran interpreted (no translation yet)\n";
    text += "# rom sha256 " + (rom.empty() ? std::string(kRomSha256) : rom) + "\n";
    char buf[32];
    for (uint32_t k : all) {
        snprintf(buf, sizeof buf, "%06X %s\n", k >> 3, kStateNames[k & 7]);
        text += buf;
    }
    for (uint32_t k : sa1) {
        snprintf(buf, sizeof buf, "A %06X %s\n", k >> 3, kStateNames[k & 7]);
        text += buf;
    }
    for (const std::string& r : ram) text += r + "\n";
    for (const auto& t : tiles)
        for (const std::string& pic : t.second) {
            snprintf(buf, sizeof buf, "T %03X %u ", t.first & 0x3FF, t.first >> 10);
            text += buf + pic + "\n";
        }
    for (uint32_t o = 0, n = cart.romSize(); o < n;) {
        if (!(data[o >> 3] & (1 << (o & 7)))) { o++; continue; }
        uint32_t e = o;
        while (e + 1 < n && (data[(e + 1) >> 3] & (1 << ((e + 1) & 7)))) e++;
        snprintf(buf, sizeof buf, "D %06X-%06X\n", o, e);
        text += buf;
        o = e + 1;
    }
#ifdef __DJGPP__
    // (DOS: an 8.3 name, GAME.TRC -> GAME.TR_; GAME.TRC.tmp can't be made)
    std::string tmp = path.substr(0, path.size() - 1) + "_";
#else
    std::string tmp = path + ".tmp";
#endif
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f) return;
        f.write(text.data(), (std::streamsize)text.size());
        if (!f) return;
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) == 0) {
        engine->codeRecordChanged = false;
        cart.sa1Chip().codeRecordChanged = false;
        cart.dataMarksNew = 0;
    }
}
