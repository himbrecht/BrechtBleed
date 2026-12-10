#include "TapeEngine.h"

namespace tape
{
const Model models[numModels] = {
    //  name          hp     lp      lpQ   bumpHz bumpDb bumpQ tilt  bias  hissDb wow  flut
    { "Studio",      25.0f, 18000.0f, 0.71f,  80.0f, 1.5f, 0.8f,  0.0f, 0.05f, -54.0f, 0.3f, 0.3f },
    { "Cassette",    40.0f, 12000.0f, 0.80f, 100.0f, 2.0f, 0.9f, -2.0f, 0.12f, -46.0f, 1.0f, 1.0f },
    { "Chrome",      35.0f, 15000.0f, 0.75f, 9000.0f, 1.5f, 0.8f,  0.0f, 0.10f, -50.0f, 0.8f, 0.8f },
    { "VCR",         60.0f,  8000.0f, 1.00f, 3000.0f, 2.5f, 1.0f, -3.0f, 0.18f, -44.0f, 1.0f, 1.0f },
    { "Camcorder",  120.0f,  6500.0f, 1.20f, 2000.0f, 4.0f, 1.2f, -4.0f, 0.20f, -42.0f, 1.1f, 1.2f },
    { "Dictaphone", 300.0f,  3500.0f, 1.50f, 1200.0f, 5.0f, 1.5f, -6.0f, 0.25f, -38.0f, 1.0f, 1.4f },
    { "Toy",        500.0f,  2800.0f, 2.00f, 1500.0f, 6.0f, 2.0f, -6.0f, 0.30f, -36.0f, 1.1f, 1.8f },
};

namespace
{
constexpr float centreMs = 15.0f;        // resting delay of the tape read point; wow and snags swing around it
constexpr float wowDepthMs = 4.5f;       // read-point swing at Wow = 1 (before the model's scale)
constexpr float flutterDepthMs = 0.35f;  // same for Flutter
constexpr float spreadOffsetMs = 1.2f;   // Spread: left reads this much earlier, right this much later
constexpr float hotGain = 2.8f;          // Hot: about +9 dB into the tape stage
constexpr float humAmp = 0.003f;         // about -50 dBFS
constexpr double humHz = 60.0;
constexpr double cyberRateHz = 11025.0;  // Cyber: sample-and-hold rate
constexpr double cyberSmoothHz = 5500.0; // Cyber: low-pass after the hold
constexpr double failureLowCutHz = 30.0; // pops and crinkles lose everything below this
constexpr double gateEnergy = 1.0e-8;    // about -80 dBFS RMS: input quieter than this is not matched against
} // namespace

void Biquad::lowpass (double fs, double f, double q)
{
    const double w0 = juce::MathConstants<double>::twoPi * juce::jmin (f, fs * 0.45) / fs;
    const double cs = std::cos (w0), alpha = std::sin (w0) / (2.0 * q);
    set ((1 - cs) / 2, 1 - cs, (1 - cs) / 2, 1 + alpha, -2 * cs, 1 - alpha);
}

void Biquad::highpass (double fs, double f, double q)
{
    const double w0 = juce::MathConstants<double>::twoPi * juce::jmin (f, fs * 0.45) / fs;
    const double cs = std::cos (w0), alpha = std::sin (w0) / (2.0 * q);
    set ((1 + cs) / 2, -(1 + cs), (1 + cs) / 2, 1 + alpha, -2 * cs, 1 - alpha);
}

void Biquad::peak (double fs, double f, double gainDb, double q)
{
    const double A = std::pow (10.0, gainDb / 40.0);
    const double w0 = juce::MathConstants<double>::twoPi * juce::jmin (f, fs * 0.45) / fs;
    const double cs = std::cos (w0), alpha = std::sin (w0) / (2.0 * q);
    set (1 + alpha * A, -2 * cs, 1 - alpha * A, 1 + alpha / A, -2 * cs, 1 - alpha / A);
}

void Biquad::highShelf (double fs, double f, double gainDb)
{
    const double A = std::pow (10.0, gainDb / 40.0);
    const double w0 = juce::MathConstants<double>::twoPi * juce::jmin (f, fs * 0.45) / fs;
    const double cs = std::cos (w0), sn = std::sin (w0);
    const double beta = 2.0 * std::sqrt (A) * (sn / 2.0 * std::sqrt (2.0)); // shelf slope 1
    set (A * ((A + 1) + (A - 1) * cs + beta),
         -2 * A * ((A - 1) + (A + 1) * cs),
         A * ((A + 1) + (A - 1) * cs - beta),
         (A + 1) - (A - 1) * cs + beta,
         2 * ((A - 1) - (A + 1) * cs),
         (A + 1) - (A - 1) * cs - beta);
}

void Engine::prepare (double sampleRate)
{
    fs = sampleRate;
    model = -1;      // forces the model filters to be redesigned on the next block
    shelfSat = -1.0f;
    lastSat = lastInG = lastHy = -1.0f;
    snapSmoothers = true;
    satStage.prepare (fs);
    humOsc.prepare (fs, humHz, 0.0);

    for (int c = 0; c < 2; ++c)
    {
        auto& s = ch[c];
        s.dl.prepare (fs, 0.1);
        s.nz.prepare (fs, 0.1);
        // Different seeds and phases per channel, so that Spread gives two unrelated tape transports.
        s.mod.prepare (fs, (uint32_t) (c + 1), c * 1.9);
        s.fail.prepare (fs, (uint32_t) (c * 7717 + 12345));
        s.noise = Rng ((uint32_t) (c * 31337 + 99));

        for (auto* f : { &s.hp, &s.lp, &s.bump, &s.tilt, &s.pre, &s.de, &s.hissLp, &s.cyberLp, &s.failHp1, &s.failHp2 })
            f->reset();

        s.cyberLp.lowpass (fs, cyberSmoothHz, 0.707);
        // Two cascaded 12 dB/oct high-passes keep the failure thumps out of the low end.
        s.failHp1.highpass (fs, failureLowCutHz, 0.707);
        s.failHp2.highpass (fs, failureLowCutHz, 0.707);

        s.vuEnergy = 0;
        s.hold = 0;
        s.srPhase = 0;
    }

    for (auto* s : { &wowS, &flutS, &satS, &failS, &blendS, &outS, &inS, &hissS, &humS, &bypassS, &matchS, &spreadS, &hystS })
        s->reset (fs, 0.03); // 30 ms ramps: no zipper noise, and switches crossfade instead of clicking

    inEnergy = outEnergy = 0;
    matchGain = 1.0f;
}

void Engine::applyModel()
{
    const auto& m = models[model];
    for (auto& s : ch)
    {
        s.hp.highpass (fs, m.hp, 0.707);
        s.lp.lowpass (fs, m.lp, m.lpQ);
        s.bump.peak (fs, m.bumpHz, m.bumpDb, m.bumpQ);
        s.tilt.highShelf (fs, 6000.0, m.tiltDb);
        s.hissLp.lowpass (fs, juce::jmin (m.lp * 0.9f, 10000.0f), 0.707);
    }
}

// Record pre-emphasis and playback de-emphasis: highs saturate first, like real tape.
void Engine::updateShelves()
{
    const double g = 8.0 * shelfSat;
    for (auto& s : ch)
    {
        s.pre.highShelf (fs, 3000.0, g);
        s.de.highShelf (fs, 3000.0, -g);
    }
}

// Clears every piece of audio state without allocating: what a host expects on a transport stop or after a glitch.
void Engine::reset()
{
    for (auto& s : ch)
    {
        std::fill (s.dl.buf.begin(), s.dl.buf.end(), 0.0f);
        std::fill (s.nz.buf.begin(), s.nz.buf.end(), 0.0f);
        s.dl.w = s.nz.w = 0;
        for (auto* f : { &s.hp, &s.lp, &s.bump, &s.tilt, &s.pre, &s.de, &s.hissLp, &s.cyberLp, &s.failHp1, &s.failHp2 })
            f->reset();
        s.vuEnergy = 0;
        s.hold = 0;
        s.srPhase = 0;
    }
    satStage.reset();
    inEnergy = outEnergy = 0;
    matchGain = 1.0f;
    snapSmoothers = true;
}

void Engine::process (juce::AudioBuffer<float>& buf, const Params& p)
{
    const int nCh = juce::jmin (buf.getNumChannels(), 2);
    const int n = buf.getNumSamples();
    if (nCh == 0 || n == 0) return;

    // ---- per-block work: filter redesigns, saturation path and smoother targets --------------------

    if (p.model != model)
    {
        model = juce::jlimit (0, numModels - 1, p.model);
        applyModel();
    }

    if (std::abs (p.saturate - shelfSat) > 0.01f)
    {
        shelfSat = p.saturate;
        updateShelves();
    }

    const auto& m = models[model];

    // Hysteresis costs 3 to 13 times what tanh does, so it is capped at 2x oversampling. A change of path is
    // crossfaded inside the stage (the old path keeps running for 10 ms), so switching is click-free.
    const int quality = juce::jlimit (0, kNumQualities - 1, p.quality);
    satStage.select (p.hysteresis ? juce::jmin (quality, 1) : quality, p.hysteresis);

    auto aim = [snap = snapSmoothers] (Smoother& s, float v)
    {
        if (snap) s.setCurrentAndTargetValue (v); else s.setTargetValue (v);
    };
    aim (wowS, p.wow);
    aim (flutS, p.flutter);
    aim (satS, p.saturate);
    aim (failS, p.failure);
    aim (blendS, p.blend);
    aim (outS, juce::Decibels::decibelsToGain (p.outputDb));
    aim (inS, p.hot ? hotGain : 1.0f);
    aim (hissS, p.noise >= 1 ? 1.0f : 0.0f);
    aim (humS, p.noise >= 2 ? 1.0f : 0.0f);
    aim (bypassS, p.bypass ? 1.0f : 0.0f);
    aim (matchS, p.match ? 1.0f : 0.0f);
    aim (spreadS, p.spread ? 1.0f : 0.0f);
    aim (hystS, p.hysteresis ? 1.0f : 0.0f);
    snapSmoothers = false;

    const float msToSamples = 0.001f * (float) fs;
    // The wet path's resting delay. (The saturation stage adds its own 0 to 35 samples of oversampling latency on top,
    // far less than this, so Standard sounds exactly as it always did and nothing extra is reported to the host.)
    const float centre = centreMs * msToSamples;
    const float maxDelay = (float) ch[0].dl.mask - 4.0f;
    const float wowDepth = wowDepthMs * m.wowScale * msToSamples;
    const float flutDepth = flutterDepthMs * m.flutScale * msToSamples;
    const float spreadOffset = spreadOffsetMs * msToSamples;
    const float hissAmp = juce::Decibels::decibelsToGain (m.hissDb);
    const double cyberInc = cyberRateHz / fs;
    const double followK = 1.0 / (0.5 * fs);                            // loudness followers: ~0.5 s window
    const float gainK = 1.0f - std::exp (-1.0f / (0.1f * (float) fs)); // match gain: 100 ms smoothing
    const double vuK = 1.0 / (0.065 * fs);                              // VU ballistics: ~300 ms to full deflection

    // what the saturation stage is asked for, once per chunk (the stage smooths drive and bias itself)
    SatSettings satSettings;
    satSettings.saturate = p.saturate;
    satSettings.drive = 1.0f + 14.0f * p.saturate * p.saturate;
    satSettings.bias = m.bias * (0.4f + p.saturate);

    float blockPeak = 0.0f;
    float blockFailure = 0.0f;
    const float snagToMeter = 1.0f / (5.0f * msToSamples); // a full 5 ms snag reads as 1

    Modulator::Out mo[2];
    Failure::Out fo[2];
    auto& sc = scratch;

    // The host block is processed in chunks the saturation stage can take. Each chunk runs in two passes around it:
    // pass 1 is everything before the saturator (tape motion, noise, pre-emphasis), pass 2 everything after it.
    for (int off = 0; off < n; off += kMaxChunk)
    {
        const int len = juce::jmin (kMaxChunk, n - off);
        float* d[2] = { buf.getWritePointer (0) + off, nCh > 1 ? buf.getWritePointer (1) + off : nullptr };

        // ---- pass 1 --------------------------------------------------------------------------------

        for (int i = 0; i < len; ++i)
        {
            const float wow = wowS.getNextValue();
            const float flut = flutS.getNextValue();
            const float sat = satS.getNextValue();
            const float fail = failS.getNextValue();
            const float blend = blendS.getNextValue();
            const float outG = outS.getNextValue();
            const float inG = inS.getNextValue();
            const float hissG = hissS.getNextValue();
            const float humG = humS.getNextValue();
            const float byp = bypassS.getNextValue();
            const float matchOn = matchS.getNextValue();
            const float sp = nCh > 1 ? spreadS.getNextValue() : 0.0f;

            // Make-up gain after the saturator. pow and sqrt are only paid for while Saturate or Hot is moving.
            const float hy = hystS.getNextValue(); // 0 = tanh, 1 = hysteresis; ramps with the 10 ms path crossfade
            if (sat != lastSat || inG != lastInG || hy != lastHy)
            {
                lastSat = sat;
                lastInG = inG;
                lastHy = hy;
                drive = 1.0f + 14.0f * sat * sat;
                // tanh is bounded by 1, so its level falls with drive; the hysteresis path is already level-calibrated
                comp = juce::jmap (hy, std::pow (drive, -0.4f), 1.0f) / std::sqrt (inG);
            }

            // Mains hum: fundamental plus 2nd and 3rd harmonics, from one oscillator via multiple-angle identities.
            float hum = 0.0f;
            if (humG > 0.0001f)
            {
                const float s1 = (float) humOsc.s, c1 = (float) humOsc.c;
                hum = (s1 + 0.5f * (2.0f * s1 * c1) + 0.25f * (s1 * (3.0f - 4.0f * s1 * s1))) * humAmp * humG;
                humOsc.advance();
            }

            // Tape motion and failure events. With Spread off both channels share channel 1's transport, so
            // channel 2's generators are not run at all. Spread crossfades channel 2 over to its own.
            mo[0] = ch[0].mod.next();
            fo[0] = ch[0].fail.next (fail);
            if (sp > 0.0f)
            {
                mo[1] = ch[1].mod.next();
                fo[1] = ch[1].fail.next (fail);
                mo[1].wow = mo[0].wow + sp * (mo[1].wow - mo[0].wow);
                mo[1].flut = mo[0].flut + sp * (mo[1].flut - mo[0].flut);
                fo[1].gain = fo[0].gain + sp * (fo[1].gain - fo[0].gain);
                fo[1].delay = fo[0].delay + sp * (fo[1].delay - fo[0].delay);
                fo[1].add = fo[0].add + sp * (fo[1].add - fo[0].add);
            }
            else
            {
                mo[1] = mo[0];
                fo[1] = fo[0];
            }
            blockFailure = juce::jmax (blockFailure, (1.0f - fo[0].gain) * 2.0f + std::abs (fo[0].add) * 12.0f
                                                         + fo[0].delay * snagToMeter);
            const float pan = sp * juce::jlimit (-0.6f, 0.6f, 0.35f * mo[0].wow); // Spread: slow auto-pan following the wow

            const auto si = (size_t) i;
            sc.comp[si] = comp;
            sc.blend[si] = blend;
            sc.byp[si] = byp;
            sc.outG[si] = outG;
            sc.matchOn[si] = matchOn;

            for (int c = 0; c < nCh; ++c)
            {
                auto& s = ch[c];
                const float in = d[c][i];
                const float dry = std::isfinite (in) ? in : 0.0f; // a NaN or Inf from the host never gets in
                sc.dry[c][si] = dry;

                // The tape: write the input, read it back at a point that wanders with wow, flutter and snags.
                s.dl.push (dry * inG);
                const float dly = juce::jlimit (1.0f, maxDelay,
                                                centre + (c == 0 ? -spreadOffset : spreadOffset) * sp
                                                       + mo[c].wow * wowDepth * wow
                                                       + mo[c].flut * flutDepth * flut
                                                       + fo[c].delay);
                float y = s.dl.read (dly);
                y *= 1.0f + 0.12f * flut * m.flutScale * mo[c].flut; // flutter also shakes the level a little
                sc.sIn[c][si] = s.pre.process (y);                   // pre-emphasis: highs reach the saturator hotter

                // Hiss, hum and the failure crackle are "on the tape": they run through the same wow, flutter and
                // snag motion as the audio (a delay line read at the same moving position, plus the same flutter
                // tremolo and a slow wow swell), so the noise floor warbles even when nothing is playing.
                const float hiss = hissG > 0.0f ? s.hissLp.process (s.noise.bi()) * hissAmp * hissG : 0.0f;
                s.nz.push (hiss + hum + s.failHp2.process (s.failHp1.process (fo[c].add)));
                const float noiseAm = juce::jmax (0.0f, 1.0f + 0.25f * flut * m.flutScale * mo[c].flut
                                                              + 0.15f * wow * m.wowScale * mo[c].wow);
                sc.noise[c][si] = s.nz.read (dly) * noiseAm;
                sc.gain[c][si] = fo[c].gain * (c == 0 ? 1.0f + pan : 1.0f - pan); // failure drops and the Spread pan
            }
        }

        // ---- saturation, the whole chunk -------------------------------------------------------------

        const float* satIn[2] = { sc.sIn[0].data(), sc.sIn[1].data() };
        float* satOut[2] = { sc.sOut[0].data(), sc.sOut[1].data() };
        satStage.process (satIn, satOut, nCh, len, satSettings);

        // ---- pass 2 --------------------------------------------------------------------------------

        for (int i = 0; i < len; ++i)
        {
            const auto si = (size_t) i;
            const float mg = 1.0f + sc.matchOn[si] * (matchGain - 1.0f); // loudness match, applied one sample late
            double dryPow = 0, mixPow = 0;

            for (int c = 0; c < nCh; ++c)
            {
                auto& s = ch[c];
                float y = s.de.process (sc.sOut[c][si] * sc.comp[si]); // de-emphasis puts the highs back

                // Tape model EQ.
                y = s.hp.process (y);
                y = s.lp.process (y);
                y = s.bump.process (y);
                y = s.tilt.process (y);

                y = (y + sc.noise[c][si]) * sc.gain[c][si];
                if (! std::isfinite (y)) y = 0.0f; // belt and braces: nothing non-finite reaches the mix or the followers

                // Cyber: sample-and-hold at 11 kHz with no anti-alias filter in front (the aliasing is the point),
                // then a low-pass to take the edge off the steps.
                if (p.cyber)
                {
                    s.srPhase += cyberInc;
                    if (s.srPhase >= 1.0) { s.srPhase -= 1.0; s.hold = y; }
                    y = s.cyberLp.process (s.hold);
                }

                const float dry = sc.dry[c][si];
                const float mix = dry * (1.0f - sc.blend[si]) + y * sc.blend[si];
                dryPow += (double) dry * dry;
                mixPow += (double) mix * mix;

                // Bypass crossfades to the untouched input, skipping match and output gain.
                const float out = (mix * mg * sc.outG[si]) * (1.0f - sc.byp[si]) + dry * sc.byp[si];
                d[c][i] = out;
                s.vuEnergy += vuK * ((double) out * out - s.vuEnergy);
                blockPeak = juce::jmax (blockPeak, std::abs (out));
            }

            // Loudness match followers. Below the gate the target is unity, so silence is never boosted.
            inEnergy += followK * (dryPow / nCh - inEnergy);
            outEnergy += followK * (mixPow / nCh - outEnergy);
            const float target = inEnergy > gateEnergy
                                     ? juce::jlimit (0.125f, 8.0f, (float) std::sqrt (inEnergy / (outEnergy + 1.0e-12)))
                                     : 1.0f;
            matchGain += gainK * (target - matchGain);
        }
    }

    // ---- meters for the GUI, once per block --------------------------------------------------------

    wowMeter.store (juce::jlimit (0.0f, 1.0f, std::abs (mo[0].wow) * wowS.getCurrentValue() * 0.4f));
    flutterMeter.store (juce::jlimit (0.0f, 1.0f, std::abs (mo[0].flut) * flutS.getCurrentValue() * 0.4f));
    failureMeter.store (juce::jlimit (0.0f, 1.0f, blockFailure));
    matchGainDb.store (juce::Decibels::gainToDecibels (1.0f + matchS.getCurrentValue() * (matchGain - 1.0f)));
    for (int c = 0; c < 2; ++c)
        outLevelDb[c].store ((float) (10.0 * std::log10 (ch[juce::jmin (c, nCh - 1)].vuEnergy + 1.0e-10)));
    outPeak.store (blockPeak);
}
} // namespace tape
