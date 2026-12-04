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
    long rerecords = -1;
    bool pal = false;

    // Does the ROM match the movie's romChecksum (MD5 of PRG+CHR, as FCEUX
    // hashes it)? 1 = yes, 0 = no, -1 = the movie has none we can read.
    int checksumMatches(const std::vector<uint8_t>& ines) const;

private:
    struct Frame { uint8_t pad[2]; uint8_t commands; };
    std::vector<Frame> pads;
    std::string checksum;                        // the header's value, as written
};

#endif
