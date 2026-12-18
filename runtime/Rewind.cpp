// Rewind history. See Rewind.hpp.
#include "Rewind.hpp"

#include <algorithm>
#include <cstdio>

RewindHistory::RewindHistory(int intervalFrames, int maxSnapshots)
{
    setLimits(intervalFrames, maxSnapshots);
}

void RewindHistory::setLimits(int intervalFrames, int maxSnapshots)
{
    interval = std::max(1, intervalFrames);
    capacity = std::max(1, maxSnapshots);
    while ((int)snaps.size() > capacity) snaps.pop_front();
}

void RewindHistory::clear()
{
    snaps.clear();
}

bool RewindHistory::due() const
{
    // The first one a second in (past the blank screen at power on)
    if (snaps.empty()) return now >= 60;
    return now >= snaps.back().frame + (uint64_t)interval;
}

void RewindHistory::add(std::vector<uint8_t>& state, std::vector<uint16_t>& thumb, uint64_t frame)
{
    if (!snaps.empty() && frame <= snaps.back().frame) return;   // (a state load got in between)
    Snapshot s;
    if ((int)snaps.size() >= capacity)
    {
        s = std::move(snaps.front());   // reuse the oldest one's memory
        snaps.pop_front();
    }
    s.state.swap(state);
    s.thumb.swap(thumb);
    s.frame = frame;
    snaps.push_back(std::move(s));
}

int RewindHistory::ageSeconds(size_t i) const
{
    if (i >= snaps.size() || snaps[i].frame >= now) return 0;
    return (int)((now - snaps[i].frame + 30) / 60);
}

void RewindHistory::keepUpTo(size_t i)
{
    if (i + 1 < snaps.size()) snaps.erase(snaps.begin() + i + 1, snaps.end());
}

int RewindHistory::indexSecondsAgo(int seconds) const
{
    if (snaps.empty()) return -1;
    uint64_t back = (uint64_t)seconds * 60;
    for (int i = (int)snaps.size() - 1; i >= 0; i--)
        if (now >= snaps[i].frame && now - snaps[i].frame >= back) return i;
    return 0;
}

// 2x2 average
void RewindHistory::makeThumb(const uint32_t* picture, std::vector<uint16_t>& out)
{
    out.resize((size_t)THUMB_W * THUMB_H);
    for (int y = 0; y < THUMB_H; y++)
    {
        const uint32_t* r0 = picture + (y * 2) * 256;
        const uint32_t* r1 = r0 + 256;
        uint16_t* d = &out[(size_t)y * THUMB_W];
        for (int x = 0; x < THUMB_W; x++)
        {
            uint32_t p[4] = {r0[x * 2], r0[x * 2 + 1], r1[x * 2], r1[x * 2 + 1]};
            int r = 0, g = 0, b = 0;
            for (uint32_t c : p) { r += (c >> 16) & 255; g += (c >> 8) & 255; b += c & 255; }
            d[x] = (uint16_t)(((r / 4 >> 3) << 11) | ((g / 4 >> 2) << 5) | (b / 4 >> 3));
        }
    }
}

void RewindHistory::makeThumb(const uint16_t* picture, std::vector<uint16_t>& out)
{
    out.resize((size_t)THUMB_W * THUMB_H);
    for (int y = 0; y < THUMB_H; y++)
    {
        const uint16_t* r0 = picture + (y * 2) * 256;
        const uint16_t* r1 = r0 + 256;
        uint16_t* d = &out[(size_t)y * THUMB_W];
        for (int x = 0; x < THUMB_W; x++)
        {
            uint16_t p[4] = {r0[x * 2], r0[x * 2 + 1], r1[x * 2], r1[x * 2 + 1]};
            int r = 0, g = 0, b = 0;
            for (uint16_t c : p) { r += c >> 11; g += (c >> 5) & 63; b += c & 31; }
            d[x] = (uint16_t)(((r / 4) << 11) | ((g / 4) << 5) | (b / 4));
        }
    }
}

bool RewindHistory::saveThumb(const std::string& path, const std::vector<uint16_t>& thumb)
{
    if (thumb.size() != (size_t)THUMB_W * THUMB_H) return false;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(thumb.data(), sizeof(uint16_t), thumb.size(), f) == thumb.size();
    return std::fclose(f) == 0 && ok;
}

bool RewindHistory::loadThumb(const std::string& path, std::vector<uint16_t>& thumb)
{
    thumb.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<uint16_t> t((size_t)THUMB_W * THUMB_H + 1);
    size_t n = std::fread(t.data(), sizeof(uint16_t), t.size(), f);
    std::fclose(f);
    if (n != (size_t)THUMB_W * THUMB_H) return false;   // not one of ours
    t.pop_back();
    thumb.swap(t);
    return true;
}
