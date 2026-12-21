#ifndef NES2CPP_INTERPRETER_HPP
#define NES2CPP_INTERPRETER_HPP

// Code record: which (PRG chunk, address) ran as an instruction and which
// were entered from elsewhere. The recorder (make trace) logs everything it
// runs; a converted game logs the code it had to interpret because it
// wasn't translated, so the next build can translate it
// (converter/banked.py --trace reads the same format).

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

class CodeLog
{
public:
    // Loads the file if it exists; new locations are merged into it
    CodeLog(const std::string& path, bool verbose);
    ~CodeLog();

    void instruction(int chunk, int address)
    {
        if (code.insert(key(chunk, address)).second) changed = true;
    }
    void entry(int chunk, int address)
    {
        if (entries.insert(key(chunk, address)).second) changed = true;
    }
    void ram(int address);                // code running outside ROM (only reported)
    // Code in RAM entered at pc, known by the hash of its bytes (Engine::logRamEntry):
    // saved as "R pc hash start:bytes ..." lines, which the converter translates
    bool hasRamCode(int pc, uint64_t hash) const { return ramImages.count({pc & 0xffff, hash}) != 0; }
    void ramCode(int pc, uint64_t hash, const std::string& line)
    {
        if (ramImages.emplace(std::make_pair(pc & 0xffff, hash), line).second) changed = true;
    }
    // Data use (recorder only): what a ROM byte read as data ended up as
    // ("pal", "nt", "oam0", "ptrlo" ...), for tools/trace2asm.py. Saved as
    // "D chunk address kind [detail]" lines, which the converter ignores.
    bool tracksData() const { return verbose; }
    void data(int chunk, int address, const char* kind, const char* detail = "");
    // What a RAM byte is (recorder only): "joy", "ppu 2000", "ptr" ... saved as
    // "V address kind [detail]" lines, for trace2asm's variable names
    void var(int address, const char* kind, const char* detail = "");
    // A JSR as it ran: "J callerChunk callerAddress targetChunk target context"
    // (context: main, nmi or irq): which bank the call landed in, and where
    // each routine runs
    void call(int chunk, int address, int targetChunk, int target, const char* context);
    // An indexed RAM access (lda base,x): the range of indexes seen for each
    // base and register, saved as "A base x|y min max" lines (RAM arrays)
    void array(int base, char reg, int index);
    // A CHR ROM tile (16-byte index) drawn as background (kind 1) and/or a
    // sprite (2), and the four NES colors it was drawn in: one "T tile kind
    // colors" line per palette seen (up to MAX_TILE_PALETTES, first seen first)
    void tile(uint32_t index, uint8_t kind, const uint8_t colors[4]);

    // The ROM the record is for (SHA-256, see Sha256.hpp), saved as "# rom sha256 HEX".
    // If the file was made for another ROM (two games built under one name),
    // it's moved aside to NAME-<its hash>.trace and this record starts empty.
    void setRom(const std::string& sha256);
    bool hasChanges() const { return changed; }
    size_t added() const { return addedCount; }          // new instructions since loading
    size_t ramAdded() const { return ramAddedCount; }    // new pieces of code in RAM
    bool save();                          // when changed
    const std::string& file() const { return path; }

private:
    static uint32_t key(int chunk, int address) { return ((uint32_t)chunk << 16) | (address & 0xffff); }
    std::string path;
    bool verbose;
    std::string romSha256, fileRomSha256;   // set by setRom / read from the file
    std::set<uint32_t> code, entries;
    std::set<std::string> dataUses;       // "D ..." lines
    static constexpr size_t MAX_TILE_PALETTES = 8;
    struct Tile { uint8_t kind = 0; std::vector<uint32_t> colors; };
    std::map<uint32_t, Tile> tiles;       // "T ..." lines
    std::map<uint32_t, std::pair<uint8_t, uint8_t>> arrays;   // (base << 8 | reg) -> index min, max
    std::set<int> ramSeen;
    std::map<std::pair<int, uint64_t>, std::string> ramImages;   // "R ..." lines
    size_t loaded = 0, addedCount = 0, ramLoaded = 0, ramAddedCount = 0;
    bool changed = false;
};

#endif
