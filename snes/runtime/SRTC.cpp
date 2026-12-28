#include "SRTC.hpp"
#include <cstdlib>
#include <cstring>
#include <ctime>

static const uint32_t dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
static bool leap(uint32_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

void SNESSRTC::run(uint64_t clock)
{
    if (secondStart > clock) secondStart = clock;
    while (clock - secondStart >= 21477272) { secondStart += 21477272; tickSecond(); }
}

uint8_t SNESSRTC::digit(int i) const
{
    switch (i) {
    case 0: return (uint8_t)(t.second % 10);
    case 1: return (uint8_t)(t.second / 10);
    case 2: return (uint8_t)(t.minute % 10);
    case 3: return (uint8_t)(t.minute / 10);
    case 4: return (uint8_t)(t.hour % 10);
    case 5: return (uint8_t)(t.hour / 10);
    case 6: return (uint8_t)(t.day % 10);
    case 7: return (uint8_t)(t.day / 10);
    case 8: return (uint8_t)t.month;
    case 9: return (uint8_t)(t.year % 10);
    case 10: return (uint8_t)(t.year / 10 % 10);
    case 11: return (uint8_t)(t.year / 100);
    case 12: return (uint8_t)t.weekday;
    }
    return 0;
}

void SNESSRTC::setDigit(int i, uint8_t d)
{
    switch (i) {
    case 0: t.second = t.second / 10 * 10 + d; break;
    case 1: t.second = d * 10 + t.second % 10; break;
    case 2: t.minute = t.minute / 10 * 10 + d; break;
    case 3: t.minute = d * 10 + t.minute % 10; break;
    case 4: t.hour = t.hour / 10 * 10 + d; break;
    case 5: t.hour = d * 10 + t.hour % 10; break;
    case 6: t.day = t.day / 10 * 10 + d; break;
    case 7: t.day = d * 10 + t.day % 10; break;
    case 8: t.month = d; break;
    case 9: t.year = t.year / 10 * 10 + d; break;
    case 10: t.year = t.year / 100 * 100 + d * 10 + t.year % 10; break;
    case 11: t.year = d * 100 + t.year % 100; break;
    case 12: t.weekday = d; break;
    }
}

uint8_t SNESSRTC::read(uint16_t a)
{
    if ((a & 1) || mode != READ) return 0;
    if (index < 0) { index++; return 15; }
    if (index > 12) { index = -1; return 15; }
    return digit(index++);
}

void SNESSRTC::write(uint16_t a, uint8_t v)
{
    if (!(a & 1)) return;
    v &= 15;
    if (v == 0xD) { mode = READ; index = -1; return; }
    if (v == 0xE) { mode = COMMAND; return; }
    if (v == 0xF) return;
    if (mode == COMMAND) {
        if (v == 0) { mode = WRITE; index = 0; }
        else if (v == 4) { mode = READY; index = -1; t = { 0, 0, 0, 0, 0, 0, 0 }; }
        else mode = READY;
        return;
    }
    if (mode == WRITE && index >= 0 && index < 12) {
        setDigit(index++, v);
        if (index == 12) t.weekday = weekdayOf(1000 + t.year, t.month, t.day);   // (the chip works it out)
    }
}

void SNESSRTC::tickSecond()
{
    if (++t.second < 60) return;
    t.second = 0;
    if (++t.minute < 60) return;
    t.minute = 0;
    if (++t.hour < 24) return;
    t.hour = 0;
    nextDay();
}

void SNESSRTC::nextDay()
{
    t.weekday = (t.weekday + 1) % 7;
    uint32_t days = dim[(t.month + 11) % 12] + (t.month == 2 && leap(t.year));
    if (t.day++ < days) return;
    t.day = 1;
    if (t.month++ < 12) return;
    t.month = 1;
    t.year = (t.year + 1) & 0xFFF;
}

// 0 = Sunday. (The chip counts years from 1000; the game writes 3 digits)
uint32_t SNESSRTC::weekdayOf(uint32_t year, uint32_t month, uint32_t day)
{
    if (year < 1000) year = 1000;
    if (month < 1) month = 1;
    if (month > 12) month = 12;
    if (day < 1) day = 1;
    if (day > 31) day = 31;
    uint32_t sum = 0;
    for (uint32_t y = 1000; y < year; y++) sum += leap(y) ? 366 : 365;
    for (uint32_t m = 1; m < month; m++) sum += dim[m - 1] + (m == 2 && leap(year));
    sum += day - 1;
    return (sum + 3) % 7;                 // 1000-01-01 was a Wednesday
}

void SNESSRTC::fromHost(long long when)
{
    time_t tt = (time_t)when;
    struct tm* tm = localtime(&tt);
    if (!tm) return;
    t.second = tm->tm_sec > 59 ? 59 : (uint32_t)tm->tm_sec;
    t.minute = (uint32_t)tm->tm_min;
    t.hour = (uint32_t)tm->tm_hour;
    t.day = (uint32_t)tm->tm_mday;
    t.month = (uint32_t)tm->tm_mon + 1;
    t.year = 900 + (uint32_t)tm->tm_year;   // (the chip's years count from 1000)
    t.weekday = (uint32_t)tm->tm_wday;
}

void SNESSRTC::saveClock(uint8_t* out) const
{
    for (int i = 0; i < 8; i++) out[i] = (uint8_t)(digit(i * 2) | digit(i * 2 + 1) << 4);
    long long now = (long long)time(nullptr);
    for (int i = 0; i < 8; i++) out[8 + i] = (uint8_t)(now >> (i * 8));
}

void SNESSRTC::loadClock(const uint8_t* in)
{
    const char* fixed = getenv("SNES_RTC_TIME");
    if (fixed) { fromHost(atoll(fixed)); return; }
    long long saved = 0;
    for (int i = 0; i < 8; i++) saved |= (long long)in[8 + i] << (i * 8);
    if (saved == 0 || saved == -1) { fromHost((long long)time(nullptr)); return; }
    t = { 0, 0, 0, 0, 0, 0, 0 };
    for (int i = 0; i < 8; i++) { setDigit(i * 2, in[i] & 15); setDigit(i * 2 + 1, in[i] >> 4); }
    long long gone = (long long)time(nullptr) - saved;
    if (gone > 0 && gone < 100LL * 366 * 86400) {
        for (long long d = gone / 86400; d > 0; d--) nextDay();
        for (long long n = gone % 86400; n > 0; n--) tickSecond();
    }
}
