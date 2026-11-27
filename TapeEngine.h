// Brecht Bleed tape engine: all of the audio processing, independent of the plugin wrapper and the GUI.
//
// Signal flow per channel (see Engine::process):
//
//   input -> [Hot gain] -> tape delay line (read point moved by wow, flutter and failure snags)
//         -> flutter tremolo -> pre-emphasis -> tanh saturation -> de-emphasis -> tape model EQ --+
//                                                                                                |
//   hiss + hum + failure crackle -> noise delay line (same moving read point) -> tremolo --------+
//                                                                                                |
//         -> failure volume drops -> spread auto-pan -> [Cyber sample-rate reduction] -> blend with dry
//         -> loudness match -> output gain -> bypass crossfade -> output
//
// Everything here runs on the audio thread: no allocation, locks or system calls after prepare().
#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <cmath>
#include <vector>

namespace tape
{
constexpr float pi = juce::MathConstants<float>::pi;

// One block's worth of control values, copied from the plugin parameters by the processor.
struct Params
{
    int model = 1;          // index into models[]
    float saturate = 0.3f;  // 0..1
    float wow = 0.25f;      // 0..1
    float flutter = 0.25f;  // 0..1
    float failure = 0.1f;   // 0..1
    float blend = 0.75f;    // 0 = dry, 1 = wet
    float outputDb = 0.0f;
    int noise = 0;          // 0 off, 1 hiss, 2 hiss + hum
    bool hot = false;       // +9 dB into the tape stage
    bool cyber = false;     // sample-rate reduction
    bool spread = false;    // independent tape motion per channel
    bool bypass = false;
    bool match = true;      // auto gain: output loudness follows input loudness
};

// A tape machine voicing. The EQ values shape the tone; the scales say how unsteady its transport is.
struct Model
{
    const char* name;
    float hp, lp, lpQ;            // band limits (Hz) and resonance of the low-pass
    float bumpHz, bumpDb, bumpQ;  // head bump / presence peak
    float tiltDb;                 // high shelf at 6 kHz
    float bias;                   // DC offset into the saturator: more bias = more even harmonics
    float hissDb;                 // hiss level when Noise is on
    float wowScale, flutScale;    // multipliers on the Wow and Flutter knobs
};

constexpr int numModels = 7;
extern const Model models[numModels];

// Small, fast xorshift32 generator. Deterministic per seed, so renders are repeatable.
struct Rng
{
    uint32_t s;
    explicit Rng (uint32_t seed = 1) : s (seed != 0 ? seed : 1u) {}
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uni() { return (float) (next() >> 8) * (1.0f / 16777216.0f); } // [0, 1)
    float bi() { return uni() * 2.0f - 1.0f; }                           // [-1, 1)
};

// Transposed direct form II biquad. Coefficients and state are double so that the very low
// cut-offs (25 Hz at 192 kHz) stay accurate.
struct Biquad
{
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;

    float process (float x)
    {
        const double in = x;
        const double y = b0 * in + z1;
        z1 = b1 * in - a1 * y + z2;
        z2 = b2 * in - a2 * y;
        return (float) y;
    }

    void reset() { z1 = z2 = 0; }

    // RBJ cookbook designs. Frequencies are clamped below Nyquist.
    void lowpass (double fs, double f, double q);
    void highpass (double fs, double f, double q);
    void peak (double fs, double f, double gainDb, double q);
    void highShelf (double fs, double f, double gainDb);

private:
    void set (double nb0, double nb1, double nb2, double a0, double na1, double na2)
    {
        b0 = nb0 / a0; b1 = nb1 / a0; b2 = nb2 / a0; a1 = na1 / a0; a2 = na2 / a0;
    }
};

// Fractional delay line with cubic Hermite read. Moving the read point is what bends the pitch.
struct DelayLine
{
    std::vector<float> buf; // power-of-two length so wrapping is a bit mask
    int mask = 0, w = 0;

    void prepare (double fs, double maxSeconds)
    {
        int n = 1;
        while (n < (int) (fs * maxSeconds) + 4) n <<= 1;
        buf.assign ((size_t) n, 0.0f);
        mask = n - 1;
        w = 0;
    }

    void push (float x) { buf[(size_t) w] = x; w = (w + 1) & mask; }

    // d >= 1: delay in samples relative to the newest pushed sample.
    float read (float d) const
    {
        const int i0 = (int) d;
        const float t = d - (float) i0;
        const int p = w - 1 - i0;
        const float xm1 = buf[(size_t) ((p + 1) & mask)];
        const float x0 = buf[(size_t) (p & mask)];
        const float x1 = buf[(size_t) ((p - 1) & mask)];
        const float x2 = buf[(size_t) ((p - 2) & mask)];
        const float c1 = 0.5f * (x1 - xm1);
        const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
        const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * t + c2) * t + c1) * t + x0;
    }
};

// Sine oscillator that rotates a unit vector each sample: four multiplies, no trig calls.
// Both sin and cos of the current phase are available, which the hum uses for its harmonics.
struct Osc
{
    double s = 0, c = 1, cw = 1, sw = 0;

    void prepare (double fs, double hz, double phase)
    {
        const double w = juce::MathConstants<double>::twoPi * hz / fs;
        cw = std::cos (w);
        sw = std::sin (w);
        s = std::sin (phase);
        c = std::cos (phase);
    }

    void advance()
    {
        const double ns = s * cw + c * sw;
        c = c * cw - s * sw;
        s = ns;
    }
};

// White noise through three cascaded one-pole low-passes (so the result is smooth
// enough to use as a delay modulator), normalised to unit standard deviation.
struct SmoothNoise
{
    Rng rng;
    double y1 = 0, y2 = 0, y3 = 0, a = 0, norm = 1;

    void prepare (double fs, double fc, uint32_t seed)
    {
        rng = Rng (seed);
        a = 1.0 - std::exp (-juce::MathConstants<double>::twoPi * fc / fs);
        y1 = y2 = y3 = 0;

        // Impulse response of the cascade is a^3 (n+1)(n+2)/2 b^n; sum its square for the gain.
        const double b = 1.0 - a;
        double energy = 0, bn = 1.0;
        for (int n = 0; bn > 1.0e-12; ++n, bn *= b * b)
        {
            const double h = a * a * a * 0.5 * (n + 1.0) * (n + 2.0) * std::pow (b, n);
            energy += h * h;
        }
        norm = 1.0 / std::sqrt (energy / 3.0); // white noise in [-1, 1] has variance 1/3
    }

    float next()
    {
        y1 += a * ((double) rng.bi() - y1);
        y2 += a * (y1 - y2);
        y3 += a * (y2 - y3);
        return (float) (y3 * norm);
    }
};

// Tape transport unsteadiness. Wow = slow smooth drift (1.5 Hz noise + 1.2 Hz capstan wobble),
// flutter = fast twitchy drift (8 Hz noise + 6.1 Hz wobble). Both outputs have roughly unit RMS.
struct Modulator
{
    struct Out { float wow = 0, flut = 0; };

    SmoothNoise wn, fn;
    Osc wosc, fosc;

    void prepare (double fs, uint32_t seed, double phaseOffset)
    {
        wn.prepare (fs, 1.5, seed * 7919u + 1u);
        fn.prepare (fs, 8.0, seed * 104729u + 3u);
        wosc.prepare (fs, 1.2, phaseOffset);
        fosc.prepare (fs, 6.1, phaseOffset * 2.3);
    }

    Out next()
    {
        Out o;
        o.wow = 0.65f * wn.next() + 0.35f * 1.414f * (float) wosc.s;
        o.flut = 0.8f * fn.next() + 0.2f * 1.414f * (float) fosc.s;
        wosc.advance();
        fosc.advance();
        return o;
    }
};

// Random tape malfunctions, all scaled by the Failure knob (f):
//   drops    - the level dips for 150..600 ms
//   snags    - the tape catches: the read point is pushed back and released (a pitch dip and recovery)
//   crinkles - short bursts of high-passed noise
//   pops     - soft low-passed thuds
struct Failure
{
    struct Out { float gain = 1, delay = 0, add = 0; }; // level multiplier, extra delay (samples), crackle to add

    Rng rng;
    double fs = 44100;
    bool dropOn = false, snagOn = false;
    float dropT = 0, dropLen = 1, dropDepth = 0;
    float snagT = 0, snagLen = 1, snagAmp = 0;
    float burstEnv = 0, burstDecay = 0.99f, burstRamp = 1, burstRampInc = 1;
    float popEnv = 0, popDecay = 0.99f, popSign = 1, popLp = 0;
    Biquad burstHp;

    // Per-sample event probabilities, recomputed only when the knob value changes.
    float lastF = -1.0f, pDrop = 0, pSnag = 0, pCrinkle = 0, pPop = 0;

    void prepare (double sampleRate, uint32_t seed)
    {
        fs = sampleRate;
        rng = Rng (seed);
        burstHp.highpass (fs, 2500.0, 0.707);
        burstHp.reset();
        dropOn = snagOn = false;
        burstEnv = popEnv = popLp = 0;
        lastF = -1.0f;
    }

    Out next (float f)
    {
        if (f > 0.001f)
        {
            if (f != lastF)
            {
                lastF = f;
                const float dt = (float) (1.0 / fs);
                pDrop = 0.6f * f * f * dt;            // events per second at f = 1: 0.6 drops,
                pSnag = 0.5f * f * f * dt;            // 0.5 snags,
                pCrinkle = 3.0f * f * dt;             // 3 crinkles
                pPop = 3.0f * f * std::sqrt (f) * dt; // and 3 pops
            }

            if (! dropOn && rng.uni() < pDrop) startDrop (f);
            if (! snagOn && rng.uni() < pSnag) startSnag (f);
            if (rng.uni() < pCrinkle) startCrinkle (f);
            if (rng.uni() < pPop) startPop (f);
        }

        Out o;

        if (dropOn) // sin^2 window: fades down and back up with no click
        {
            const float s = std::sin (pi * dropT / dropLen);
            o.gain = 1.0f - dropDepth * s * s;
            if (++dropT >= dropLen) dropOn = false;
        }

        if (snagOn)
        {
            const float s = std::sin (pi * snagT / snagLen);
            o.delay = snagAmp * s * s;
            if (++snagT >= snagLen) snagOn = false;
        }

        if (burstEnv > 1.0e-5f) // crinkle: 3 ms fade-in, exponential decay
        {
            o.add += burstEnv * burstRamp * burstHp.process (rng.bi());
            burstRamp = std::min (1.0f, burstRamp + burstRampInc);
            burstEnv *= burstDecay;
        }

        // Pops are low-passed so they thud softly instead of clicking.
        if (popEnv > 1.0e-5f || std::abs (popLp) > 1.0e-5f)
        {
            popLp += 0.2f * (popEnv * popSign - popLp);
            o.add += popLp;
            popEnv *= popDecay;
        }

        return o;
    }

private:
    void startDrop (float f)
    {
        dropOn = true;
        dropT = 0;
        dropLen = (float) fs * (0.15f + 0.45f * rng.uni());
        dropDepth = (0.25f + 0.5f * rng.uni()) * (0.4f + 0.6f * f);
    }

    void startSnag (float f)
    {
        snagOn = true;
        snagT = 0;
        snagLen = (float) fs * (0.25f + 0.55f * rng.uni());
        snagAmp = (float) fs * 0.001f * (1.0f + 4.0f * rng.uni()) * (0.4f + 0.6f * f); // 1..5 ms
    }

    void startCrinkle (float f)
    {
        burstEnv = (0.008f + 0.04f * f) * rng.uni();
        burstRamp = 0.0f;
        burstRampInc = 1.0f / ((float) fs * 0.003f);
        burstDecay = std::exp (-1.0f / ((float) fs * (0.005f + 0.03f * rng.uni())));
    }

    void startPop (float f)
    {
        popEnv = (0.015f + 0.10f * rng.uni()) * std::sqrt (f);
        popSign = rng.uni() < 0.5f ? -1.0f : 1.0f;
        popDecay = std::exp (-1.0f / ((float) fs * 0.0015f));
    }
};

// tanh saturation with first-order antiderivative anti-aliasing: instead of tanh(x) it outputs the
// average of tanh between the previous and current input, (F(x) - F(xPrev)) / (x - xPrev) with
// F = log(cosh). That removes most of the aliasing a plain waveshaper would add, without oversampling.
struct Saturator
{
    double xPrev = 0, fPrev = 0;
    bool primed = false;    // false until the first sample, so there is no start-up step
    bool fPrevValid = false; // fPrev is computed lazily: a steady input never needs it

    static double logcosh (double x)
    {
        const double a = std::abs (x);
        return a + std::log1p (std::exp (-2.0 * a)) - 0.6931471805599453; // overflow-safe form
    }

    float process (float xin)
    {
        const double x = xin;
        if (! primed) { xPrev = x; primed = true; fPrevValid = false; }

        const double dx = x - xPrev;
        double y;
        if (std::abs (dx) < 1.0e-5)
        {
            y = std::tanh (0.5 * (x + xPrev)); // the quotient is ill-conditioned here; use the midpoint
            fPrevValid = false;
        }
        else
        {
            if (! fPrevValid) fPrev = logcosh (xPrev);
            const double f = logcosh (x);
            y = (f - fPrev) / dx;
            fPrev = f;
            fPrevValid = true;
        }
        xPrev = x;
        return (float) y;
    }
};

class Engine
{
public:
    // Call before playback and whenever the sample rate changes. Allocates; not for the audio thread.
    void prepare (double sampleRate);

    // Processes a mono or stereo buffer in place.
    void process (juce::AudioBuffer<float>& buffer, const Params& p);

    // Meter values for the GUI, written once per block by the audio thread.
    std::atomic<float> wowMeter { 0.0f };     // 0..1, how far the wow is deflecting the tape right now
    std::atomic<float> flutterMeter { 0.0f }; // same for flutter
    std::atomic<float> failureMeter { 0.0f }; // 0..1, how hard the failure events are hitting right now
    std::atomic<float> matchGainDb { 0.0f };  // gain currently applied by loudness match
    std::atomic<float> outLevelDb[2] { { -100.0f }, { -100.0f } }; // VU-style output level per channel (dBFS rms)
    std::atomic<float> outPeak { 0.0f };                           // sample peak of the last block

private:
    struct Chan
    {
        DelayLine dl; // the tape: audio
        DelayLine nz; // the tape: hiss, hum and failure crackle, read at the same moving point
        Biquad hp, lp, bump, tilt; // tape model EQ
        Biquad pre, de;            // pre-/de-emphasis around the saturator
        Biquad hissLp, cyberLp, failHp1, failHp2;
        Saturator sat;
        Modulator mod;
        Failure fail;
        Rng noise;
        double vuEnergy = 0; // mean-square follower for the VU meter
        double srPhase = 0;  // Cyber: sample-and-hold phase
        float hold = 0;      // Cyber: held sample
    };

    void applyModel();
    void updateShelves();

    double fs = 44100;
    int model = -1;           // model whose filters are currently set, -1 = none yet
    float shelfSat = -1.0f;   // Saturate value the emphasis shelves were last designed for
    bool snapSmoothers = true; // first block after prepare(): jump straight to the parameter values
    Osc humOsc;
    Chan ch[2];

    // Saturator settings derived from Saturate and Hot. Recomputed only while those are moving.
    float lastSat = -1.0f, lastInG = -1.0f;
    float drive = 1.0f, comp = 1.0f, bias = 0.0f, biasDc = 0.0f;

    using Smoother = juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>;
    Smoother wowS, flutS, satS, failS, blendS, outS, inS, hissS, humS, bypassS, matchS, spreadS;

    // Loudness match state: slow RMS followers on the dry input and the processed mix.
    double inEnergy = 0, outEnergy = 0;
    float matchGain = 1.0f;
};
} // namespace tape
