#ifndef NES2CPP_INTERPRETER_HPP
#define NES2CPP_INTERPRETER_HPP

// Code record: which (PRG chunk, address) ran as an instruction and which
// were entered from elsewhere. The recorder (make trace) logs everything it
// runs; a converted game logs the code it had to interpret because it
// wasn't translated, so the next build can translate it
// (converter/banked.py --trace reads the same format).

#include <cstdint>
#include <set>
#include <string>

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
    // Data use (recorder only): what a ROM byte read as data ended up as
    // ("pal", "nt", "oam0", "ptrlo" ...), for tools/trace2asm.py. Saved as
    // "D chunk address kind [detail]" lines, which the converter ignores.
    bool tracksData() const { return verbose; }
    void data(int chunk, int address, const char* kind, const char* detail = "");

    bool hasChanges() const { return changed; }
    size_t added() const { return addedCount; }
    bool save();                          // when changed
    const std::string& file() const { return path; }

private:
    static uint32_t key(int chunk, int address) { return ((uint32_t)chunk << 16) | (address & 0xffff); }
    std::string path;
    bool verbose;
    std::set<uint32_t> code, entries;
    std::set<std::string> dataUses;       // "D ..." lines
    std::set<int> ramCode;
    size_t loaded = 0, addedCount = 0;
    bool changed = false;
};

#endif
