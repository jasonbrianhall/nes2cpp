// SNES games in nes2cpp's front end: see SnesHost.hpp
#include "SnesHost.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>

extern const char kRomSha256[];

SnesHostEngine::SnesHostEngine(const uint8_t* rom, size_t size, const SnesEngine::BankFn* b,
                               const SnesEngine::RamNative* ram, int sampleRate)
    : banks(b), frame32(SnesEngine::SCREEN_W * SnesEngine::SCREEN_H, 0xff000000u)
{
    if (!core.load(rom, size)) stopReason = "the built-in ROM didn't load";
    core.setNative(banks);
    core.setRamNative(ram);
#ifdef SNES2CPP_STANDALONE
    core.setNoInterpreter(true);
#endif
    core.setAudioFormat(sampleRate, true);
}

void SnesHostEngine::setButtons(int pad, uint16_t buttons)
{
    SNESPad& p = core.pad(pad);
    for (int k = 0; k < 12; k++)
        p.setButtonState(Player(pad), (ControllerButton)k, (buttons & (0x8000 >> k)) != 0);
}

void SnesHostEngine::convertFrame()
{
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
            convertFrame();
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
bool CodeLog::hasChanges() const { return engine && engine->codeRecordChanged; }
size_t CodeLog::added() const { return engine ? engine->codeRecord.size() : 0; }
size_t CodeLog::ramAdded() const { return engine ? engine->ramRecord.size() : 0; }

void CodeLog::save()
{
    if (!engine || path.empty()) return;
    std::set<uint32_t> all = engine->codeRecord;
    std::set<std::string> ram;
    for (const auto& r : engine->ramRecord) ram.insert(r.second);
    std::ifstream in(path);
    std::string line;
    bool sameRom = true;
    while (std::getline(in, line)) {
        if (line.rfind("# rom sha256 ", 0) == 0) { sameRom = line.substr(13, 64) == (rom.empty() ? kRomSha256 : rom); continue; }
        if (line.empty() || line[0] == '#' || !sameRom) continue;
        if (line[0] == 'R') { ram.insert(line); continue; }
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
    for (const std::string& r : ram) text += r + "\n";
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary);
        if (!f) return;
        f.write(text.data(), (std::streamsize)text.size());
        if (!f) return;
    }
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) == 0) engine->codeRecordChanged = false;
}
