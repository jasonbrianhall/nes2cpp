#ifndef NES2CPP_MOVIE_HPP
#define NES2CPP_MOVIE_HPP

// FCEUX movies (.fm2): the controller input of a run, one record per frame
// from power-on. Playback feeds them to the game frame by frame.
//
// Supported: text and binary input logs, a gamepad (or nothing) in each
// port, the Four Score (four gamepads, fourscore 1), the Soft Reset and Hard
// Reset commands. Not supported (load() says so): movies that start from a
// savestate, the Zapper.
//
// nes2cpp isn't cycle-exact, so a movie made on FCEUX can drift out of step
// with the game (most often when the game reads input on a lag frame, or
// seeds randomness from timing). Movies made on nes2cpp itself replay exactly.
//
// MovieRecorder writes them: GAME --record run.fm2, and every session of a
// standalone build (no interpreter) goes to <config>/<game>.fm2, so a normal
// build can replay it (GAME --movie) and record the code it ran. Its header
// can carry the battery RAM the session started with (batteryRam, hex), so
// the replay starts from the same save.
//
// SNES games (built with SNES2CPP) have their own movies, .snesmovie: the
// same text layout as FM2's, with a 12-button pad field in BizHawk's SNES
// order, so each frame reads like
//     |0|UDLRsSYBXAlr|............|
// (s Select, S Start, l and r the shoulder buttons; '.' not pressed). The
// header starts with "snes2cpp movie 1" and names the ROM by its SHA-256
// (romSha256); batteryRam is the cartridge's SRAM. Command 1 or 2 in the
// first field: the Reset button. "multitap 1": made with the Super Multitap,
// four pad fields a frame (fourScore() is true for it). "cpuTurbo 2" (or 3):
// made with Game > CPU Turbo on, which plays it back with the same turbo
// (cpuTurbo()); a movie is made with one turbo all through.

#include <cstdint>
#include <string>
#include <vector>

class Movie
{
public:
    bool load(const std::string& path, std::string& error);

    size_t frames() const { return pads.size(); }
    // Buttons for a frame (0 = the first frame after power-on), in Engine's
    // setButtons() layout: A $80, B $40, Select $20, Start $10, Up $08,
    // Down $04, Left $02, Right $01 (SNES: SnesHostEngine's, A $8000 B
    // Select Start Up Down Left Right X Y L R $0010). Past the end: 0.
    uint16_t buttons(size_t frame, int pad) const;   // pad 0-1; 2-3 with the Four Score
    bool fourScore() const { return fourscore; }  // the movie was made with the Four Score
    int cpuTurbo() const { return turbo; }        // SNES: the CPU turbo it was made with (1: off)
    bool resetAt(size_t frame) const;            // Soft or Hard Reset on this frame

    // Header facts for messages
    std::string romFilename, author;
    std::vector<uint8_t> battery;                // batteryRam: the save the run started from (nes2cpp)
    long rerecords = -1;
    bool pal = false;

    // Does the ROM match the movie's romChecksum (MD5 of PRG+CHR, as FCEUX
    // hashes it)? 1 = yes, 0 = no, -1 = the movie has none we can read.
    // (SNES: its romSha256 against the built-in ROM's, kRomSha256.)
    int checksumMatches(const std::vector<uint8_t>& ines) const;
    // The romChecksum value for this ROM ("base64:..." of the MD5 of PRG+CHR;
    // SNES: the built-in ROM's SHA-256, whatever ines holds)
    static std::string checksumOf(const std::vector<uint8_t>& ines);
    // The file name ending of a movie: ".fm2", or ".snesmovie" for SNES games
    static const char* extension();

private:
    friend class MovieRecorder;
    bool loadSnes(const std::vector<uint8_t>& data, std::string& error);
    struct Frame { uint16_t pad[4]; uint8_t commands; };   // pad 2-3: the Four Score's
    std::vector<Frame> pads;
    bool fourscore = false;
    int turbo = 1;
    std::string checksum;                        // the header's value, as written
};

class MovieRecorder
{
public:
    // The buttons the game gets at frame f, set where a playing movie sets
    // them (Engine::onFrame). Anything recorded after f is dropped (a state
    // was loaded: the run goes on from there).
    void frame(uint64_t f, uint16_t pad0, uint16_t pad1, uint16_t pad2 = 0, uint16_t pad3 = 0);
    // Recorded with the Four Score (all four pads go in the movie); a movie
    // goes on with it as it started
    bool fourScore = false;
    // SNES: made with the CPU turbo (2 or 3; 1 off), the same all through
    int cpuTurbo = 1;
    void reset(uint64_t f);                       // the Reset button, at frame f
    // Go on from a save state's own recording (the movie saved next to it)
    void continueFrom(const Movie& movie);
    size_t frames() const { return lines.size(); }
    // Only the first f frames (the recording up to a state made at frame f)
    void keepFrames(uint64_t f) { if (lines.size() > f) lines.resize((size_t)f); }

    // Header: the ROM's name and checksum (empty when unknown) and the
    // battery RAM the run started from (empty: none)
    std::string romFilename, romChecksum;
    std::vector<uint8_t> battery;
    long rerecords = 0;                           // states loaded

    bool save(const std::string& path, std::string& error) const;

private:
    std::vector<Movie::Frame> lines;
};

#endif
