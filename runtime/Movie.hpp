#ifndef NES2CPP_MOVIE_HPP
#define NES2CPP_MOVIE_HPP

// FCEUX movies (.fm2): the controller input of a run, one record per frame
// from power-on. Playback feeds them to the game frame by frame.
//
// Supported: text and binary input logs, a gamepad (or nothing) in each
// port, the Soft Reset and Hard Reset commands. Not supported (load() says
// so): movies that start from a savestate, the Four Score, the Zapper.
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
    // Down $04, Left $02, Right $01. Past the end: 0.
    uint8_t buttons(size_t frame, int pad) const;
    bool resetAt(size_t frame) const;            // Soft or Hard Reset on this frame

    // Header facts for messages
    std::string romFilename, author;
    std::vector<uint8_t> battery;                // batteryRam: the save the run started from (nes2cpp)
    long rerecords = -1;
    bool pal = false;

    // Does the ROM match the movie's romChecksum (MD5 of PRG+CHR, as FCEUX
    // hashes it)? 1 = yes, 0 = no, -1 = the movie has none we can read.
    int checksumMatches(const std::vector<uint8_t>& ines) const;
    // The romChecksum value for this ROM ("base64:..." of the MD5 of PRG+CHR)
    static std::string checksumOf(const std::vector<uint8_t>& ines);

private:
    friend class MovieRecorder;
    struct Frame { uint8_t pad[2]; uint8_t commands; };
    std::vector<Frame> pads;
    std::string checksum;                        // the header's value, as written
};

class MovieRecorder
{
public:
    // The buttons the game gets at frame f, set where a playing movie sets
    // them (Engine::onFrame). Anything recorded after f is dropped (a state
    // was loaded: the run goes on from there).
    void frame(uint64_t f, uint8_t pad0, uint8_t pad1);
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
