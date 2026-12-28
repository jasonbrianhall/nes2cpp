#ifndef SNES_SRTC_HPP
#define SNES_SRTC_HPP

/*
 * Sharp's S-RTC clock, on Daikaijuu Monogatari II. The game talks to it a
 * nibble at a time: writes to $2801 ($E: command, $0: set the time, $4:
 * clear it, $D: read), reads from $2800 ($F, then seconds, minutes, hours,
 * day, month and year a digit at a time, then the weekday, then $F).
 *
 * The time goes by with the console's clock, starting from the host's
 * when there's no saved time (or from SNES_RTC_TIME, seconds since 1970,
 * for tests). It's kept after the game's battery RAM (16 bytes).
 */

#include <cstdint>
#include "StateIO.hpp"

class SNESSRTC
{
public:
    void reset() { mode = READ; index = -1; }
    void run(uint64_t clock);
    uint8_t read(uint16_t a);
    void write(uint16_t a, uint8_t v);
    void saveClock(uint8_t* out) const;
    void loadClock(const uint8_t* in);
    void serialize(StateIO& s) { s.pod(t); s.pod(mode); s.pod(index); s.pod(secondStart); }

private:
    enum { READY, COMMAND, READ, WRITE };
    struct Time { uint32_t second, minute, hour, day, month, year, weekday; } t = { 0, 0, 0, 1, 1, 1000, 0 };
    int32_t mode = READ, index = -1;
    uint64_t secondStart = 0;
    uint8_t digit(int i) const;
    void setDigit(int i, uint8_t v);
    void tickSecond();
    void nextDay();
    static uint32_t weekdayOf(uint32_t year, uint32_t month, uint32_t day);
    void fromHost(long long when);
};

#endif
