#ifndef NES2CPP_REWIND_HPP
#define NES2CPP_REWIND_HPP

// Rewind (from WarpNES): save states kept in memory while the game runs, one
// a second, each with a small picture of the screen. The rewind menu (L1 on
// a pad, Backspace) shows the pictures to pick a point to go back to; quick
// rewind (R1, \) jumps back about five seconds.
//
// The game is native code, so a state can only be made at an instruction
// boundary (Engine::requestSaveState, ready a frame or so later): the front
// end asks when due() says so and hands the state to add() when it comes.
// Ages count the engine's frames, which go on through Reset and are restored
// with a state, so they stay right after a rewind.

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

class RewindHistory
{
public:
    // Thumbnails: the 256x240 picture at half size
    enum { THUMB_W = 128, THUMB_H = 120 };

    struct Snapshot
    {
        std::vector<uint8_t> state;      // Engine save state
        std::vector<uint16_t> thumb;     // THUMB_W x THUMB_H, RGB565
        uint64_t frame;                  // Engine::frameCount() it was made at
    };

    // intervalFrames: frames between snapshots; maxSnapshots: how many are
    // kept (the oldest go first)
    RewindHistory(int intervalFrames = 60, int maxSnapshots = 300);
    void setLimits(int intervalFrames, int maxSnapshots);

    void clear();
    // The engine's frame count now. (A snapshot is tagged with the count when
    // it's handed over, which can be a frame past the one in the state.)
    void setNow(uint64_t frame) { now = frame; }
    // Time for another snapshot
    bool due() const;
    // A snapshot made at frame (state and thumb are taken, swapped out)
    void add(std::vector<uint8_t>& state, std::vector<uint16_t>& thumb, uint64_t frame);

    // Oldest first
    size_t count() const { return snaps.size(); }
    const Snapshot& at(size_t i) const { return snaps[i]; }
    // Seconds between snapshot i and now (at 60 frames a second)
    int ageSeconds(size_t i) const;
    // Going back to snapshot i: the ones after it are another timeline now
    void keepUpTo(size_t i);
    // The newest snapshot at least `seconds` old (or the oldest there is);
    // -1 if there are none
    int indexSecondsAgo(int seconds) const;

    // The 256x240 picture at THUMB_W x THUMB_H, from ARGB8888 or RGB565
    static void makeThumb(const uint32_t* picture, std::vector<uint16_t>& out);
    static void makeThumb(const uint16_t* picture, std::vector<uint16_t>& out);

    // Thumbnail files (save-state slots keep one next to them): the
    // THUMB_W x THUMB_H RGB565 picture as it is in memory
    static bool saveThumb(const std::string& path, const std::vector<uint16_t>& thumb);
    static bool loadThumb(const std::string& path, std::vector<uint16_t>& thumb);

private:
    std::deque<Snapshot> snaps;
    int interval = 60, capacity = 300;
    uint64_t now = 0;
};

#endif
