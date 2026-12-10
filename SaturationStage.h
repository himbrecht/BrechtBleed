// The tape saturation stage of Brecht Bleed, built on the DSP Framework (G:\Coding\DSP Framework):
//
//   Tanh      dsp::Saturator, first-order antiderivative anti-aliasing (ADAA), optional 2x / 4x oversampling
//   Hysteresis  Jiles-Atherton magnetic hysteresis (dsp::JilesAtherton) with the same oversampling, a bias offset
//             for even harmonics, and a level calibration so it sits at about the same loudness as Tanh
//
// All oversampling configurations are allocated once in prepare(), so switching quality or mode on the audio thread
// never allocates: select() just clears the state of the newly chosen path. Each path is block based (max
// kMaxChunk samples) and keeps its own smoothers for drive and bias.
//
// Latency: ADAA alone adds half a sample; each oversampling stage adds the framework oversampler's linear-phase
// latency (latencySamples(): 30 samples at 2x, 35 at 4x, Medium quality). It is small next to the tape's 15 ms resting
// delay, which the wet path always has, so the plugin reports nothing extra to the host.
//
// Switching path (quality or mode): the old path keeps running for 10 ms while the new one, started from a clean
// state, is crossfaded in, so there is no click and no dip.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include <dsp/core/math.hpp>
#include <dsp/core/process_spec.hpp>
#include <dsp/filters/dc_blocker.hpp>
#include <dsp/nonlinear/hysteresis.hpp>
#include <dsp/nonlinear/saturator.hpp>
#include <dsp/oversampling/halfband.hpp>
#include <dsp/parameters/smoother.hpp>

namespace tape
{
constexpr int kMaxChunk = 512; // the largest block the stage is given; the engine chunks host blocks to this
constexpr int kNumQualities = 3; // 0 = no oversampling (ADAA only), 1 = 2x, 2 = 4x

// What the engine hands the stage once per chunk. `saturate` is the knob (0..1), `drive` the tanh drive derived
// from it (linear gain into the nonlinearity), `bias` the asymmetry for even harmonics.
struct SatSettings
{
    float saturate = 0.0f, drive = 1.0f, bias = 0.0f;
};

// ---------------------------------------------------------------------------------------------
// Hysteresis path: field H = drive * x + bias  ->  Jiles-Atherton magnetisation M  ->  output.
// The framework normalises M by chi * drive (chi = the model's small-signal gain) so quiet signals pass at unity;
// a calibrated factor then brings a -12 dBFS tone back to its input level at every drive setting.
// ---------------------------------------------------------------------------------------------
class HysteresisPath
{
public:
    static constexpr double kRefField = 0.05; // field amplitude at which chi is measured (the framework's reference)
    static constexpr double driveMinDb = -12.0, driveMaxDb = 24.0;

    static dsp::JilesAthertonParams modelParams() { return {}; } // the framework defaults: Ms 1, a 1, k 0.5, c 0.3

    // Linear gain into the field for a Saturate value.
    static double driveDbFor (float saturate) { return driveMinDb + (driveMaxDb - driveMinDb) * (double) saturate; }

    void prepare (double fs, int stages)
    {
        stages_ = stages;
        factor_ = (std::size_t) 1 << stages;
        latency_ = 0;
        for (auto& ch : ch_)
        {
            ch.ja.setParams (modelParams());
            ch.dc.set (fs, 10.0);
            ch.wet.assign ((std::size_t) kMaxChunk, 0.0f);
            if (stages_ > 0)
            {
                ch.os.prepare (stages_, (std::size_t) kMaxChunk, dsp::OversampleQuality::Medium);
                latency_ = ch.os.latencySamples();
            }
        }
        gB_.assign ((std::size_t) kMaxChunk, 0.0);
        bB_ = sB_ = gB_;
        gS_.prepare (fs, 0.02); bS_.prepare (fs, 0.02); sS_.prepare (fs, 0.02);
        chi_ = dsp::JilesAtherton::smallSignalGain (modelParams(), kRefField);
    }

    void reset()
    {
        for (auto& ch : ch_)
        {
            ch.ja.reset();
            ch.dc.reset();
            if (stages_ > 0) ch.os.reset();
        }
    }

    int latency() const { return latency_; }
    double smallSignalGain() const { return chi_; }

    // gd = linear drive, scale = level calibration for that drive. `snap` jumps the smoothers to the targets.
    void process (const float* const* in, float* const* out, int nCh, int n, double gd, double bias, double scale, bool snap)
    {
        if (snap) { gS_.reset (gd); bS_.reset (bias); sS_.reset (scale); }
        else { gS_.setTarget (gd); bS_.setTarget (bias); sS_.setTarget (scale); }
        for (int i = 0; i < n; ++i)
        {
            gB_[(size_t) i] = gS_.next();
            bB_[(size_t) i] = bS_.next();
            sB_[(size_t) i] = sS_.next();
        }
        for (int c = 0; c < nCh && c < 2; ++c)
            channel (ch_[(size_t) c], in[c], out[c], n);
    }

private:
    struct Chan
    {
        dsp::JilesAtherton ja;
        dsp::Oversampler<float> os;
        dsp::DCBlocker<double> dc;
        std::vector<float> wet;
    };

    void channel (Chan& ch, const float* in, float* out, int n)
    {
        auto field = [&] (float s, double g, double b) { return g * dsp::clamp (static_cast<double> (dsp::sanitize (s)), -1.0e6, 1.0e6) + b; };

        if (stages_ > 0)
        {
            float* up = ch.os.upsample (in, (size_t) n);
            for (int i = 0; i < n; ++i)
            {
                const double g = gB_[(size_t) i], inv = sB_[(size_t) i] / (chi_ * g), b = bB_[(size_t) i];
                for (std::size_t j = 0; j < factor_; ++j)
                {
                    float& s = up[(size_t) i * factor_ + j];
                    s = static_cast<float> (ch.ja.process (field (s, g, b)) * inv);
                }
            }
            ch.os.downsample ((size_t) n, ch.wet.data());
            for (int i = 0; i < n; ++i)
                out[i] = static_cast<float> (ch.dc.process (static_cast<double> (ch.wet[(size_t) i])));
        }
        else
        {
            for (int i = 0; i < n; ++i)
            {
                const double g = gB_[(size_t) i], inv = sB_[(size_t) i] / (chi_ * g), b = bB_[(size_t) i];
                out[i] = static_cast<float> (ch.dc.process (ch.ja.process (field (in[i], g, b)) * inv));
            }
        }
    }

    int stages_ = 0, latency_ = 0;
    std::size_t factor_ = 1;
    double chi_ = 0.1;
    dsp::OnePoleSmoother<double> gS_, bS_, sS_;
    std::vector<double> gB_, bB_, sB_;
    std::array<Chan, 2> ch_;
};

// ---------------------------------------------------------------------------------------------
class SaturationStage
{
public:
    // Allocates every configuration. Not for the audio thread.
    void prepare (double sampleRate)
    {
        fs_ = sampleRate;
        for (int q = 0; q < kNumQualities; ++q)
        {
            tanh_[(size_t) q].prepare ({ fs_, (std::size_t) kMaxChunk, 2 }, q, dsp::OversampleQuality::Medium);
            hyst_[(size_t) q].prepare (fs_, q);
        }
        buildCalibration();
        stages_ = oldStages_ = 0;
        hysteresis_ = oldHysteresis_ = false;
        fadeLeft_ = 0;
        reset();
    }

    // Clears the audio state of every path (used after a transport stop, a bypass, or a bad sample).
    void reset()
    {
        for (int q = 0; q < kNumQualities; ++q)
        {
            tanh_[(size_t) q].reset();
            hyst_[(size_t) q].reset();
        }
        snap_ = true;
        fadeLeft_ = 0;
    }

    // Chooses the path. When it changes, the new path starts from a clean state and is crossfaded in over 10 ms.
    void select (int stages, bool hysteresis)
    {
        stages = juce_clamp (stages, 0, kNumQualities - 1);
        if (stages == stages_ && hysteresis == hysteresis_)
            return;
        oldStages_ = stages_;
        oldHysteresis_ = hysteresis_;
        stages_ = stages;
        hysteresis_ = hysteresis;
        // only the newly chosen path starts clean: the old one may be the other kind at the same oversampling index
        if (hysteresis_) hyst_[(size_t) stages_].reset(); else tanh_[(size_t) stages_].reset();
        snap_ = true;
        fadeLen_ = fadeLeft_ = juce_max_int (1, (int) (0.01 * fs_));
    }

    // Latency in samples of the selected path (0 for ADAA alone; the half sample of ADAA is not counted).
    int latencySamples() const { return stages_ > 0 ? hyst_[(size_t) stages_].latency() : 0; }

    void process (const float* const* in, float* const* out, int nCh, int n, const SatSettings& s)
    {
        if (fadeLeft_ > 0)
        {
            // the old path is still running; its output ramps out while the new path's ramps in
            runPath (oldStages_, oldHysteresis_, in, alt_ptrs (), nCh, n, s, false);
            runPath (stages_, hysteresis_, in, out, nCh, n, s, snap_);
            for (int i = 0; i < n; ++i)
            {
                const float t = fadeLeft_ > 0 ? 1.0f - (float) fadeLeft_ / (float) fadeLen_ : 1.0f;
                for (int c = 0; c < nCh; ++c)
                    out[c][i] = alt_[(size_t) c][(size_t) i] * (1.0f - t) + out[c][i] * t;
                if (fadeLeft_ > 0) --fadeLeft_;
            }
        }
        else
        {
            runPath (stages_, hysteresis_, in, out, nCh, n, s, snap_);
        }
        snap_ = false;
    }

private:
    static int juce_clamp (int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
    static int juce_max_int (int a, int b) { return a > b ? a : b; }
    static float juce_max (float a, float b) { return a > b ? a : b; }

    float* const* alt_ptrs() { altPtr_[0] = alt_[0].data(); altPtr_[1] = alt_[1].data(); return altPtr_; }

    void runPath (int stages, bool hysteresis, const float* const* in, float* const* out, int nCh, int n, const SatSettings& s, bool snap)
    {
        if (hysteresis)
        {
            const double db = HysteresisPath::driveDbFor (s.saturate);
            hyst_[(size_t) stages].process (in, out, nCh, n, std::pow (10.0, db / 20.0), (double) s.bias, scaleFor (db), snap);
        }
        else
        {
            dsp::SaturatorParams p;
            p.shape = dsp::waveshape::Shape::Tanh;
            p.driveDb = 20.0f * std::log10 (juce_max (s.drive, 1.0e-3f));
            p.bias = s.bias;
            p.adaa = true;
            p.compensate = false;
            p.dcBlockHz = 10.0f;
            p.mix = 1.0f;
            p.outputDb = 0.0f;
            auto& sat = tanh_[(size_t) stages];
            sat.setParams (p);
            if (snap) sat.reset(); // jump the smoothers to the new targets (state is clear already)
            sat.process (in, out, (std::size_t) nCh, (std::size_t) n);
        }
    }

    // Level calibration of the hysteresis path: a table over the drive range of the factor that makes a -12 dBFS sine
    // come out as loud as it went in. Rate independence means a short simulation at any sample rate gives the answer.
    void buildCalibration()
    {
        const auto params = HysteresisPath::modelParams();
        const double chi = dsp::JilesAtherton::smallSignalGain (params, HysteresisPath::kRefField);
        for (int k = 0; k < kCalPoints; ++k)
        {
            const double db = HysteresisPath::driveMinDb + (HysteresisPath::driveMaxDb - HysteresisPath::driveMinDb) * k / (kCalPoints - 1);
            const double gd = std::pow (10.0, db / 20.0);
            dsp::JilesAtherton ja;
            ja.setParams (params);
            const int spp = 128, cycles = 3;
            double inE = 0, outE = 0;
            for (int cyc = 0; cyc < cycles; ++cyc)
                for (int i = 0; i < spp; ++i)
                {
                    const double x = 0.25 * std::sin (dsp::two_pi<double> * i / spp);
                    const double y = ja.process (gd * x) / (chi * gd);
                    if (cyc == cycles - 1) { inE += x * x; outE += y * y; }
                }
            cal_[(size_t) k] = std::sqrt (inE / std::max (outE, 1.0e-30));
        }
    }

    double scaleFor (double driveDb) const
    {
        const double pos = (driveDb - HysteresisPath::driveMinDb) / (HysteresisPath::driveMaxDb - HysteresisPath::driveMinDb) * (kCalPoints - 1);
        const int i = juce_clamp ((int) pos, 0, kCalPoints - 2);
        const double t = dsp::clamp (pos - i, 0.0, 1.0);
        return cal_[(size_t) i] * (1.0 - t) + cal_[(size_t) i + 1] * t;
    }

    static constexpr int kCalPoints = 13;
    double fs_ = 44100.0;
    int stages_ = 0, oldStages_ = 0, fadeLen_ = 1, fadeLeft_ = 0;
    bool hysteresis_ = false, oldHysteresis_ = false, snap_ = true;
    std::array<std::array<float, kMaxChunk>, 2> alt_ {}; // the old path's output during a crossfade
    float* altPtr_[2] = { nullptr, nullptr };
    std::array<dsp::Saturator<float, 2>, kNumQualities> tanh_;
    std::array<HysteresisPath, kNumQualities> hyst_;
    std::array<double, kCalPoints> cal_ {};
};
} // namespace tape
