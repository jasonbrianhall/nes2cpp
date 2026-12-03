#ifndef NES2CPP_APU_HPP
#define NES2CPP_APU_HPP

#include <cstdint>
#include <vector>

// Frame-based APU: two pulse channels, triangle and noise (no DMC samples),
// plus MMC5's 8-bit PCM channel.
// Register writes update state; endFrame() renders one frame of audio.
class APU
{
public:
    explicit APU(int sampleRate = 44100);
    void write(uint16_t address, uint8_t value);
    uint8_t readStatus();
    void endFrame(std::vector<int16_t>& out);
    // 8-bit DAC (MMC5's PCM channel, $5011): games stream samples into it, so
    // writes keep their CPU cycle within the frame
    void pcmWrite(uint8_t value, int cycle);
    // Save states: the APU is plain data, saved as a whole (Engine.cpp)

private:
    struct Envelope
    {
        bool start = false, loop = false, constant = false;
        uint8_t period = 0, divider = 0, decay = 0;
        void clock();
        uint8_t volume() const { return constant ? period : decay; }
    };
    struct Pulse
    {
        bool enabled = false, negateOnesComplement = false;
        uint8_t duty = 0, length = 0;
        uint16_t timer = 0;
        Envelope env;
        bool sweepEnabled = false, sweepNegate = false, sweepReload = false;
        uint8_t sweepPeriod = 0, sweepShift = 0, sweepDivider = 0;
        double phase = 0;
        uint16_t sweepTarget() const;
        void clockSweep();
        double sample(double rate);
    };
    struct Triangle
    {
        bool enabled = false, control = false, reload = false;
        uint8_t length = 0, linearLoad = 0, linear = 0;
        uint16_t timer = 0;
        double phase = 0;
        double sample(double rate);
    };
    struct Noise
    {
        bool enabled = false, mode = false;
        uint8_t length = 0, periodIndex = 0;
        Envelope env;
        uint16_t shift = 1;
        double clockAcc = 0;
        double sample(double rate);
    };

    int sampleRate;
    static constexpr int PCM_MAX = 2048;        // writes per frame (about 14 kHz streams use ~240)
    uint8_t pcmLevel = 0;                       // level at the start of the frame being built
    uint16_t pcmCount = 0;
    uint16_t pcmCycle[PCM_MAX];
    uint8_t pcmValue[PCM_MAX];
    Pulse pulse[2];
    Triangle triangle;
    Noise noise;

    void quarterFrame();
    void halfFrame();
};

#endif
