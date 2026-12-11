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
    // ... with a cartridge's expansion audio (VRC6, Sunsoft 5B, Namco 163):
    // expansion(ctx, n) runs it n CPU cycles and returns its output summed
    // over them, where the 2A03's full mix is about 1.0
    typedef float (*Expansion)(void* ctx, uint32_t cycles);
    void endFrame(std::vector<int16_t>& out, Expansion expansion, void* ctx);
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
        uint32_t phase = 0;                     // fraction of a duty cycle, 2^32 = one cycle
        uint32_t step = 0;                      // phase advance per output sample, for stepTimer
        uint16_t stepTimer = 0xffff;
        uint16_t sweepTarget() const;
        void clockSweep();
        int sample(int rate);
    };
    struct Triangle
    {
        bool enabled = false, control = false, reload = false;
        uint8_t length = 0, linearLoad = 0, linear = 0;
        uint16_t timer = 0;
        uint32_t phase = 0;                     // as Pulse: 2^32 = the 32-step sequence
        uint32_t step = 0;
        uint16_t stepTimer = 0xffff;
        int sample(int rate);
    };
    struct Noise
    {
        bool enabled = false, mode = false;
        uint8_t length = 0, periodIndex = 0;
        Envelope env;
        uint16_t shift = 1;
        uint8_t stepIndex = 0xff;               // periodIndex that step was worked out for
        uint64_t clockAcc = 0;                  // LFSR clocks due, 32.32 fixed point
        uint64_t step = 0;                      // LFSR clocks per output sample, 32.32
        int sample(int rate);
    };

    int sampleRate;
    // Output high-pass (the NES's own 90 Hz one): the mix is all positive, so
    // without it, silence after music sat at whatever level the channels held
    // and the output jumped from there to 0 (a pop) when the last one stopped.
    // y = x - x_prev + R*y_prev, with y in 16.16 fixed point.
    int32_t hpR = 0;                            // R in 0.16
    int32_t hpPrevIn = 0;
    int64_t hpOut = 0;
    bool hpStarted = false;                     // starts from the first sample's level (no thump)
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
