// Brecht Bleed editor, in the Brecht house style: a dark, machined graphite panel where colour is kept for things
// that carry signal (the orb, lit knob ticks, the output spectrum and the LEDs). Everything is drawn in code.
//
// Layout (design size 900 x 580, scaled to the window):
//   top bar (52)     wordmark + descriptor on the left, toggle pills on the right
//   body             left column: SATURATE (hero) over MODEL / NOISE / BLEND
//                    centre:      the tape orb in a recessed well, the spectrum display under it
//                    right column: WOW over FLUTTER / FAILURE / OUTPUT
//   footer (32)      version on the left, live meters on the right
//
// Performance: the panel artwork is painted once into a cached image, the orb and spectrum repaint only when
// what they show changes, and the spectrum stops analysing once the audio has stopped and its curves have
// fallen to the floor.
#include "PluginEditor.h"
#include <juce_dsp/juce_dsp.h>

namespace
{
constexpr int designW = 900, designH = 580;
constexpr int barH = 52, footH = 32, colW = 250, gutter = 14;
constexpr int largeNameH = 18, smallNameH = 16, valueH = 20; // knob name above, value text box below

// Brecht palette, exact values from the house style.
namespace pal
{
const juce::Colour panelTop (0xff2a2e37), panelBottom (0xff1c1f25), bar (0xff111317);
const juce::Colour pill (0xff22262d), pillBorder (0x18ffffff);
const juce::Colour ink (0xffd9dee4), quiet (0xff858d98), caption (0xff6f7782);
const juce::Colour led (0xff2ee6a8), ledOff (0xff4a5058), accent (0xffff5a6e);
const juce::Colour seamDark (0x60000000), seamLight (0x0effffff);
const juce::Colour glassTop (0xff13161c), glassBottom (0xff0a0b0e);
const juce::Colour tickLow (0xffff3d7f), tickHigh (0xffffb347); // lit knob ticks use the warm pair
} // namespace pal

juce::Font font (float size, bool bold = false, float kerning = 0.0f)
{
    return juce::Font (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain)).withExtraKerningFactor (kerning);
}

// ---------------------------------------------------------------------------------------------
// LookAndFeel: machined knobs with lit ticks, toggle pills with LEDs, quiet value text.
// ---------------------------------------------------------------------------------------------
class BrechtLookAndFeel : public juce::LookAndFeel_V4
{
public:
    BrechtLookAndFeel()
    {
        setColour (juce::Slider::textBoxTextColourId, pal::quiet);
        setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    }

    juce::Font getLabelFont (juce::Label&) override { return font (12.0f); }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float start, float end, juce::Slider& s) override
    {
        const auto b = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
        const auto c = b.getCentre();
        const float outerR = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f - 4.0f;
        const float capR = 0.74f * outerR;
        const bool large = outerR > 52.0f;
        const float ang = start + pos * (end - start);
        auto at = [&] (float a, float r) { return juce::Point<float> (c.x + r * std::sin (a), c.y - r * std::cos (a)); };

        // ticks: lit up to the value in the warm pair, each with a soft glow under a crisp line
        const int n = large ? 21 : 11;
        for (int i = 0; i < n; ++i)
        {
            const float t = (float) i / (float) (n - 1);
            const bool endTick = i == 0 || i == n - 1;
            const float a = start + t * (end - start);
            const auto p0 = at (a, 0.86f * outerR), p1 = at (a, (endTick ? 1.0f : 0.95f) * outerR);
            const float width = endTick ? 1.6f : 1.3f;
            if (t <= pos + 1.0e-4f)
            {
                const auto col = pal::tickLow.interpolatedWith (pal::tickHigh, t);
                g.setColour (col.withAlpha (0.22f));
                g.drawLine (p0.x, p0.y, p1.x, p1.y, 4.5f);
                g.setColour (col);
                g.drawLine (p0.x, p0.y, p1.x, p1.y, width);
            }
            else
            {
                g.setColour (juce::Colours::white.withAlpha (endTick ? 0.35f : 0.16f));
                g.drawLine (p0.x, p0.y, p1.x, p1.y, width);
            }
        }

        // the cap throws a deep shadow to the bottom right and catches a faint sheen at the top left
        juce::Path cap;
        cap.addEllipse (c.x - capR, c.y - capR, capR * 2.0f, capR * 2.0f);
        juce::DropShadow (juce::Colour (0xa0000000), large ? 24 : 15, large ? juce::Point<int> (7, 10) : juce::Point<int> (4, 6)).drawForPath (g, cap);
        juce::DropShadow (juce::Colour (0x16ffffff), large ? 16 : 10, large ? juce::Point<int> (-5, -5) : juce::Point<int> (-3, -3)).drawForPath (g, cap);

        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff434955), c.x - capR, c.y - capR,
                                                 juce::Colour (0xff1a1d23), c.x + capR, c.y + capR, false));
        g.fillPath (cap);
        g.setColour (juce::Colour (0x1cffffff));
        g.drawEllipse (c.x - capR + 2.0f, c.y - capR + 2.0f, (capR - 2.0f) * 2.0f, (capR - 2.0f) * 2.0f, 1.2f);

        // face: the gradient runs the other way, so it reads as a shallow dish
        const float faceR = 0.84f * capR;
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff23272e), c.x + faceR, c.y + faceR,
                                                 juce::Colour (0xff343943), c.x - faceR, c.y - faceR, false));
        g.fillEllipse (c.x - faceR, c.y - faceR, faceR * 2.0f, faceR * 2.0f);

        // pointer: glow, then the line. The hero control gets the accent colour.
        const bool hero = (bool) s.getProperties().getWithDefault ("accent", false);
        const auto pc = hero ? pal::accent : juce::Colour (0xffe8ebef);
        const auto p0 = at (ang, 0.32f * capR), p1 = at (ang, 0.80f * capR);
        g.setColour (pc.withAlpha (hero ? 0.30f : 0.12f));
        g.drawLine (p0.x, p0.y, p1.x, p1.y, large ? 8.0f : 6.0f);
        g.setColour (pc);
        g.drawLine (p0.x, p0.y, p1.x, p1.y, large ? 3.0f : 2.2f);
    }

    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool, bool) override
    {
        const auto r = b.getLocalBounds().toFloat().reduced (0.5f);
        const float rad = r.getHeight() * 0.5f;
        const bool on = b.getToggleState();

        g.setColour (b.isOver() ? pal::pill.brighter (0.08f) : pal::pill);
        g.fillRoundedRectangle (r, rad);
        g.setColour (pal::pillBorder);
        g.drawRoundedRectangle (r, rad, 1.0f);

        const juce::Point<float> led (r.getX() + 16.0f, r.getCentreY());
        if (on)
        {
            g.setColour (pal::led.withAlpha (0.25f));
            g.fillEllipse (led.x - 5.0f, led.y - 5.0f, 10.0f, 10.0f);
        }
        g.setColour (on ? pal::led : pal::ledOff);
        g.fillEllipse (led.x - 3.0f, led.y - 3.0f, 6.0f, 6.0f);

        g.setColour (juce::Colours::white.withAlpha (on ? 0.92f : 0.5f));
        g.setFont (font (11.5f, true));
        g.drawText (b.getButtonText(), r.withTrimmedLeft (28.0f), juce::Justification::centredLeft);
    }
};

// ---------------------------------------------------------------------------------------------
// The orb: a glowing tape spool. Glow follows the output level, the size breathes with the wow, and the
// three rings light with flutter (inner), wow (middle) and failure (outer). Colour follows Saturate:
// cool teal/blue when clean, warm magenta/amber when driven.
// ---------------------------------------------------------------------------------------------
class Orb : public juce::Component
{
public:
    // The shared signal palette. Other components call these instead of copying colours.
    static juce::Colour lerpHsb (juce::Colour a, juce::Colour b, float t)
    {
        float ha = a.getHue(), hb = b.getHue();
        if (std::abs (hb - ha) > 0.5f) // take the short way round the hue circle
            (hb > ha ? ha : hb) += 1.0f;
        float h = ha + (hb - ha) * t;
        h -= std::floor (h);
        return juce::Colour::fromHSV (h, a.getSaturation() + (b.getSaturation() - a.getSaturation()) * t,
                                      a.getBrightness() + (b.getBrightness() - a.getBrightness()) * t, 1.0f);
    }
    static juce::Colour innerColour (float t) { return lerpHsb (juce::Colour (0xffff3d7f), juce::Colour (0xff00e5c3), t); }
    static juce::Colour outerColour (float t) { return lerpHsb (juce::Colour (0xffffb347), juce::Colour (0xff2f7bff), t); }

    struct State
    {
        float level = 0.0f;                    // output level, 0..1
        float second = 0.0f;                   // wow deflection, breathes the size
        float rings[3] = { 0.0f, 0.0f, 0.0f }; // flutter, wow, failure
        float colourT = 0.5f;                  // 0 warm .. 1 cool
        juce::String value, model;
    };

    // Repaints only if something moved enough to see.
    void show (const State& s)
    {
        auto moved = [] (float a, float b) { return std::abs (a - b) > 1.0e-3f; };
        if (! moved (s.level, st.level) && ! moved (s.second, st.second) && ! moved (s.colourT, st.colourT)
            && ! moved (s.rings[0], st.rings[0]) && ! moved (s.rings[1], st.rings[1]) && ! moved (s.rings[2], st.rings[2])
            && s.value == st.value && s.model == st.model)
            return;
        st = s;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        juce::Graphics::ScopedSaveState ss (g);
        juce::Path clip;
        clip.addRoundedRectangle (b.reduced (2.0f), 22.0f);
        g.reduceClipRegion (clip);

        const float r = 0.36f * juce::jmin (b.getWidth(), b.getHeight());
        const juce::Point<float> c (b.getCentreX(), b.getCentreY() - 6.0f);
        const float glow = 0.35f + 0.65f * st.level;
        const auto inner = innerColour (st.colourT), outer = outerColour (st.colourT);
        auto disc = [&] (float rr) { return juce::Rectangle<float> (c.x - rr, c.y - rr, rr * 2.0f, rr * 2.0f); };

        for (int i = 6; i >= 1; --i) // bloom
        {
            g.setColour (outer.withAlpha (0.09f * glow * (float) (7 - i) / 6.0f));
            g.fillEllipse (disc (r * (1.0f + 0.07f * (float) i)));
        }

        g.setColour (juce::Colour (0xff0b0d10)); // surround
        g.fillEllipse (disc (1.08f * r));

        const float bri = 0.55f + 0.45f * glow; // the tape pack
        const float cr = r * (1.0f + 0.025f * st.second);
        g.setGradientFill (juce::ColourGradient (inner.withMultipliedBrightness (bri), c.x, c.y,
                                                 outer.withMultipliedBrightness (bri), c.x + cr, c.y, true));
        g.fillEllipse (disc (cr));

        const float ringAt[3] = { 0.52f, 0.68f, 0.84f };
        for (int k = 0; k < 3; ++k)
        {
            g.setColour (juce::Colours::white.withAlpha (juce::jlimit (0.0f, 1.0f, 0.08f + 0.5f * st.rings[k] * glow)));
            g.drawEllipse (disc (ringAt[k] * cr), 1.5f);
        }

        g.setGradientFill (juce::ColourGradient (juce::Colours::white.withAlpha (0.16f), c.x, c.y - cr,
                                                 juce::Colours::transparentWhite, c.x, c.y, false));
        g.fillEllipse (disc (cr)); // sheen

        const float hr = 0.34f * r; // hub with the main value
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff3a3f47), c.x - hr, c.y - hr,
                                                 juce::Colour (0xff111316), c.x + hr, c.y + hr, false));
        g.fillEllipse (disc (hr));
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.setFont (font (15.0f, true));
        g.drawText (st.value, juce::Rectangle<float> (c.x - hr, c.y - 13.0f, hr * 2.0f, 18.0f), juce::Justification::centred);
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.setFont (font (9.5f));
        g.drawText ("D R I V E", juce::Rectangle<float> (c.x - hr, c.y + 5.0f, hr * 2.0f, 12.0f), juce::Justification::centred);

        // one caption per corner
        g.setColour (pal::caption);
        g.setFont (font (10.0f));
        const auto inside = b.reduced (18.0f, 12.0f);
        g.drawText ("TAPE MOTION", inside, juce::Justification::topLeft);
        g.drawText (st.model.toUpperCase(), inside, juce::Justification::topRight);
        g.drawText ("RINGS  FLUTTER / WOW / FAILURE", inside, juce::Justification::bottomLeft);
        g.drawText ("GLOW  OUTPUT", inside, juce::Justification::bottomRight);
    }

private:
    State st;
};

// ---------------------------------------------------------------------------------------------
// Glowing spectrum: the input as a grey silhouette, the output as a coloured glowing curve, with dotted
// markers at the tape model's band edges and head bump.
// ---------------------------------------------------------------------------------------------
class Spectrum : public juce::Component
{
public:
    Spectrum()
    {
        for (int i = 0; i < fftSize; ++i)
            hann[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) (fftSize - 1));
        for (int k = 0; k < numPoints; ++k)
            freq[(size_t) k] = loHz * std::pow (hiHz / loHz, (float) k / (float) (numPoints - 1));
        shownIn.fill (floorDb);
        shownOut.fill (floorDb);
    }

    void setModel (const tape::Model& m)
    {
        hp = m.hp;
        lp = m.lp;
        bump = m.bumpHz;
        repaint();
    }

    void setColourT (float t)
    {
        if (std::abs (t - colourT) > 1.0e-3f)
        {
            colourT = t;
            repaint();
        }
    }

    // Called at 30 Hz: pulls new audio, re-analyses, and repaints while there is something to show.
    void tick (ScopeFifo& in, ScopeFifo& out, double fs)
    {
        if (fs <= 0.0)
            return;
        sampleRate = fs;

        const int arrived = in.pullInto (ringIn, posIn) + out.pullInto (ringOut, posOut);
        if (arrived > 0)
        {
            quietFrames = 0;
            asleep = false;
        }
        else if (++quietFrames > 2)
        {
            if (asleep)
                return; // nothing playing and nothing left to fall: no work at all

            // transport stopped: feed silence so the curves decay instead of freezing on the last frame
            const int zeros = (int) (fs / 30.0);
            for (int i = 0; i < zeros; ++i)
            {
                ringIn[(size_t) posIn] = 0.0f;
                ringOut[(size_t) posOut] = 0.0f;
                posIn = (posIn + 1) & (fftSize - 1);
                posOut = (posOut + 1) & (fftSize - 1);
            }
        }

        analyse (ringIn, posIn, rawIn, 1.0f / 24.0f);
        analyse (ringOut, posOut, rawOut, 1.0f / 5.0f);

        bool allAtFloor = true;
        for (int k = 0; k < numPoints; ++k) // rise instantly, fall 1.5 dB per frame
        {
            shownIn[(size_t) k] = juce::jmax (rawIn[(size_t) k], shownIn[(size_t) k] - 1.5f);
            shownOut[(size_t) k] = juce::jmax (rawOut[(size_t) k], shownOut[(size_t) k] - 1.5f);
            allAtFloor = allAtFloor && shownIn[(size_t) k] <= floorDb && shownOut[(size_t) k] <= floorDb;
        }
        asleep = allAtFloor && quietFrames > 2;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        juce::Graphics::ScopedSaveState ss (g);
        juce::Path clip;
        clip.addRoundedRectangle (r, 16.0f);
        g.reduceClipRegion (clip);

        g.setGradientFill (juce::ColourGradient (pal::glassTop, 0.0f, r.getY(), pal::glassBottom, 0.0f, r.getBottom(), false));
        g.fillRect (r);

        const float top = r.getY() + 26.0f;
        auto xOf = [&] (float f) { return r.getX() + r.getWidth() * std::log (f / loHz) / std::log (hiHz / loHz); };
        auto yOf = [&] (float db) { return top + (0.0f - db) / -floorDb * (r.getBottom() - top); };

        // grid
        g.setColour (juce::Colour (0x10ffffff));
        for (float f : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
            g.fillRect (xOf (f), r.getY(), 1.0f, r.getHeight());
        for (float db : { -30.0f, -60.0f })
            g.fillRect (r.getX(), yOf (db), r.getWidth(), 1.0f);
        g.setColour (juce::Colour (0x55ffffff));
        g.setFont (font (10.0f));
        g.drawText ("20", juce::Rectangle<float> (r.getX() + 8.0f, r.getY() + 6.0f, 40.0f, 12.0f), juce::Justification::centredLeft);
        for (auto [f, label] : { std::pair<float, const char*> { 100.0f, "100" }, { 1000.0f, "1k" }, { 10000.0f, "10k" } })
            g.drawText (label, juce::Rectangle<float> (xOf (f) - 20.0f, r.getY() + 6.0f, 40.0f, 12.0f), juce::Justification::centred);

        // curves
        juce::Path inClosed, outOpen, outClosed;
        buildPath (shownIn, r, top, nullptr, &inClosed);
        buildPath (shownOut, r, top, &outOpen, &outClosed);

        g.setGradientFill (juce::ColourGradient (juce::Colour (0x40c8ced8), 0.0f, top, juce::Colour (0x08c8ced8), 0.0f, r.getBottom(), false));
        g.fillPath (inClosed);

        const auto inner = Orb::innerColour (colourT), outer = Orb::outerColour (colourT);
        auto band = [&] (float alpha)
        {
            return juce::ColourGradient (inner.withAlpha (alpha), xOf (juce::jmax (loHz, hp)), 0.0f,
                                         outer.withAlpha (alpha), xOf (juce::jmin (hiHz, lp)), 0.0f, false);
        };
        {
            juce::Graphics::ScopedSaveState fillState (g);
            g.reduceClipRegion (outClosed);
            g.setGradientFill (band (0.8f));
            g.fillRect (r);
            g.setGradientFill (juce::ColourGradient (pal::glassBottom.withAlpha (0.0f), 0.0f, r.getY() + r.getHeight() * 0.3f,
                                                     juce::Colour (0xe80a0b0e), 0.0f, r.getBottom(), false));
            g.fillRect (r);
        }
        const auto stroke = [] (float w) { return juce::PathStrokeType (w, juce::PathStrokeType::curved, juce::PathStrokeType::rounded); };
        for (auto [w, a] : { std::pair<float, float> { 18.0f, 0.05f }, { 10.0f, 0.09f }, { 5.0f, 0.18f } })
        {
            g.setGradientFill (band (a));
            g.strokePath (outOpen, stroke (w));
        }
        g.setGradientFill (band (1.0f));
        g.strokePath (outOpen, stroke (1.6f));

        // markers: the model's band edges in white, its head bump in the colour of the zone
        const float dashes[] = { 2.0f, 4.0f };
        g.setFont (font (10.0f));
        juce::Rectangle<float> used;
        auto marker = [&] (float f, juce::Colour col, const juce::String& text, bool labelLeft)
        {
            if (f <= loHz || f >= hiHz)
                return;
            const float x = xOf (f);
            g.setColour (col.withAlpha (0.45f));
            g.drawDashedLine ({ x, r.getY() + 20.0f, x, r.getBottom() }, dashes, 2, 1.0f);
            auto lab = labelLeft ? juce::Rectangle<float> (x - 84.0f, r.getBottom() - 18.0f, 80.0f, 12.0f)
                                 : juce::Rectangle<float> (x + 4.0f, r.getBottom() - 18.0f, 80.0f, 12.0f);
            if (lab.intersects (used))
                lab = lab.translated (0.0f, -14.0f);
            used = used.getUnion (lab);
            g.setColour (col.withAlpha (0.8f));
            g.drawText (text, lab, labelLeft ? juce::Justification::centredRight : juce::Justification::centredLeft);
        };
        marker (hp, juce::Colours::white, "HP " + hz (hp), false);
        marker (bump, outer, "BUMP " + hz (bump), false);
        marker (lp, juce::Colours::white, "LP " + hz (lp), true);
    }

private:
    static constexpr int order = 13, fftSize = 1 << order, numPoints = 160;
    static constexpr float loHz = 20.0f, hiHz = 20000.0f, floorDb = -90.0f;
    using Curve = std::array<float, (size_t) numPoints>;

    static juce::String hz (float f) { return f >= 1000.0f ? juce::String (f / 1000.0f, f >= 10000.0f ? 0 : 1) + " kHz" : juce::String (juce::roundToInt (f)) + " Hz"; }

    // Hann-windowed FFT of the latest fftSize samples, reduced to numPoints log-spaced points. Each point is the
    // power average over `octaves` of bandwidth; where that band is under 3 bins wide (the low end), it
    // interpolates between neighbouring bins in dB instead, so the curve does not become a staircase.
    void analyse (const std::vector<float>& ring, int pos, Curve& dst, float octaves)
    {
        for (int i = 0; i < fftSize; ++i)
            fftData[(size_t) i] = ring[(size_t) ((pos + i) & (fftSize - 1))] * hann[(size_t) i];
        std::fill (fftData.begin() + fftSize, fftData.end(), 0.0f);
        fft.performFrequencyOnlyForwardTransform (fftData.data());

        const float binHz = (float) sampleRate / (float) fftSize;
        const float norm = (float) fftSize * 0.25f; // a full-scale sine reads 0 dB through the Hann window
        const float half = std::pow (2.0f, octaves * 0.5f);
        const int lastBin = fftSize / 2 - 1;
        auto dbOf = [&] (float mag) { return 20.0f * std::log10 (mag / norm + 1.0e-9f); };

        for (int k = 0; k < numPoints; ++k)
        {
            const float f = freq[(size_t) k];
            const float lo = f / half / binHz, hi = f * half / binHz;
            float db;
            if (hi - lo < 3.0f)
            {
                const float bin = juce::jlimit (0.0f, (float) lastBin - 1.0f, f / binHz);
                const int i0 = (int) bin;
                const float t = bin - (float) i0;
                db = dbOf (fftData[(size_t) i0]) * (1.0f - t) + dbOf (fftData[(size_t) i0 + 1]) * t;
            }
            else
            {
                const int b0 = juce::jlimit (0, lastBin, (int) std::ceil (lo)), b1 = juce::jlimit (0, lastBin, (int) std::floor (hi));
                double power = 0.0;
                for (int i = b0; i <= b1; ++i)
                    power += (double) fftData[(size_t) i] * fftData[(size_t) i];
                power /= (double) juce::jmax (1, b1 - b0 + 1);
                db = (float) (10.0 * std::log10 (power + 1.0e-18)) - 20.0f * std::log10 (norm);
            }
            dst[(size_t) k] = juce::jlimit (floorDb, 0.0f, db);
        }
    }

    // Midpoint quadratics: smooth, and never overshoot the data.
    static void buildPath (const Curve& c, juce::Rectangle<float> r, float top, juce::Path* open, juce::Path* closed)
    {
        auto pt = [&] (int k)
        {
            return juce::Point<float> (r.getX() + r.getWidth() * (float) k / (float) (numPoints - 1),
                                       top + -c[(size_t) k] / -floorDb * (r.getBottom() - top));
        };
        juce::Path p;
        auto prev = pt (0);
        p.startNewSubPath (prev);
        for (int k = 1; k < numPoints; ++k)
        {
            const auto cur = pt (k);
            p.quadraticTo (prev, (prev + cur) * 0.5f);
            prev = cur;
        }
        p.lineTo (prev);
        if (open != nullptr)
            *open = p;
        if (closed != nullptr)
        {
            *closed = p;
            closed->lineTo (r.getRight(), r.getBottom());
            closed->lineTo (r.getX(), r.getBottom());
            closed->closeSubPath();
        }
    }

    juce::dsp::FFT fft { order };
    std::array<float, (size_t) fftSize * 2> fftData {};
    std::array<float, (size_t) fftSize> hann {};
    std::array<float, (size_t) numPoints> freq {};
    std::vector<float> ringIn = std::vector<float> ((size_t) fftSize, 0.0f), ringOut = std::vector<float> ((size_t) fftSize, 0.0f);
    int posIn = 0, posOut = 0;
    Curve rawIn {}, rawOut {}, shownIn {}, shownOut {};
    double sampleRate = 48000.0;
    int quietFrames = 0;
    bool asleep = false;
    float hp = 40.0f, lp = 12000.0f, bump = 100.0f, colourT = 0.5f;
};
} // namespace

// ---------------------------------------------------------------------------------------------
// The whole face of the plugin at design size. TapeEditor scales it to the window.
// ---------------------------------------------------------------------------------------------
class TapeEditor::Content : public juce::Component, private juce::Timer
{
public:
    explicit Content (TapeProcessor& p) : proc (p)
    {
        setLookAndFeel (&laf);
        setOpaque (true);

        setupKnob (saturate, "saturate");
        setupKnob (model, "model");
        setupKnob (noise, "noise");
        setupKnob (blend, "blend");
        setupKnob (wow, "wow");
        setupKnob (flutter, "flutter");
        setupKnob (failure, "failure");
        setupKnob (output, "output");
        saturate.getProperties().set ("accent", true); // the hero control

        setupPill (hot, "hot", "HOT");
        setupPill (cyber, "cyber", "CYBER");
        setupPill (spread, "spread", "SPREAD");
        setupPill (match, "match", "AUTO GAIN");
        setupPill (bypass, "bypass", "BYPASS");

        addAndMakeVisible (orb);
        addAndMakeVisible (spectrum);
        spectrum.setModel (tape::models[currentModel()]);

        proc.scopeActive = true;
        startTimerHz (30);
    }

    ~Content() override
    {
        proc.scopeActive = false;
        setLookAndFeel (nullptr);
    }

    void resized() override
    {
        // pills, right-aligned in the bar with a 16 px inset and 8 px gaps
        int x = designW - 16;
        for (auto [b, w] : { std::pair<juce::ToggleButton*, int> { &bypass, 96 }, { &match, 122 }, { &spread, 96 }, { &cyber, 86 }, { &hot, 70 } })
        {
            x -= w;
            b->setBounds (x, (barH - 28) / 2, w, 28);
            x -= 8;
        }

        for (int side = 0; side < 2; ++side)
        {
            const auto cells = columnCells (side);
            placeKnob (side == 0 ? saturate : wow, knobStack (cells[0], true), largeNameH);
            juce::Slider* small[2][3] = { { &model, &noise, &blend }, { &flutter, &failure, &output } };
            for (int i = 0; i < 3; ++i)
                placeKnob (*small[side][i], knobStack (cells[(size_t) i + 1], false), smallNameH);
        }

        orb.setBounds (wellArea());
        spectrum.setBounds (displayArea());
    }

    void paint (juce::Graphics& g) override
    {
        if (! staticLayer.isValid())
            renderStaticLayer();
        g.drawImage (staticLayer, getLocalBounds().toFloat());

        // footer: version on the left, live meters on the right
        const auto foot = footerArea().reduced (24, 0).toFloat();
        g.setColour (pal::quiet);
        g.setFont (font (10.5f, false, 0.1f));
        g.drawText ("V" JucePlugin_VersionString, foot, juce::Justification::centredLeft);
        g.drawText (footerText, foot, juce::Justification::centredRight);
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        if (bypass.getToggleState()) // bypassed: the body dims, the bar stays live
        {
            g.setColour (juce::Colours::black.withAlpha (0.45f));
            g.fillRect (0, barH, designW, designH - barH);
        }
    }

private:
    // ---- layout ------------------------------------------------------------------------------------

    // Column cells: one large block (250) over a row of three small knobs (150), centred in the body.
    std::array<juce::Rectangle<int>, 4> columnCells (int side) const
    {
        const int x = side == 0 ? gutter : designW - colW + gutter;
        const int w = colW - gutter * 2;
        const int bodyTop = barH + gutter, bodyH = designH - barH - footH - gutter * 2;
        const int y = bodyTop + (bodyH - 400) / 2;
        const int sw = w / 3;
        return { juce::Rectangle<int> (x, y, w, 250),
                 juce::Rectangle<int> (x, y + 250, sw, 150),
                 juce::Rectangle<int> (x + sw, y + 250, sw, 150),
                 juce::Rectangle<int> (x + sw * 2, y + 250, w - sw * 2, 150) };
    }

    // The name, knob and value of one control, stacked tightly. Large knobs fill their block; a small knob is a
    // square as wide as its cell, and its stack is centred vertically in the row.
    static juce::Rectangle<int> knobStack (juce::Rectangle<int> cell, bool large)
    {
        if (large)
            return cell;
        const int h = smallNameH + cell.getWidth() + valueH;
        return cell.withTrimmedTop ((cell.getHeight() - h) / 2).withHeight (h);
    }

    static juce::Rectangle<int> centreArea() { return { colW + gutter, barH + gutter, designW - colW * 2 - gutter * 2, designH - barH - footH - gutter * 2 }; }
    static juce::Rectangle<int> displayArea() { return centreArea().removeFromBottom (150); }
    static juce::Rectangle<int> wellArea() { auto c = centreArea(); c.removeFromBottom (150 + gutter); return c; }
    static juce::Rectangle<int> footerArea() { return { 0, designH - footH, designW, footH }; }

    void placeKnob (juce::Slider& s, juce::Rectangle<int> stack, int nameH)
    {
        s.setBounds (stack.withTrimmedTop (nameH));
        s.setTextBoxStyle (juce::Slider::TextBoxBelow, true, stack.getWidth(), valueH);
    }

    // ---- static artwork, painted once ---------------------------------------------------------------

    void renderStaticLayer()
    {
        staticLayer = juce::Image (juce::Image::ARGB, designW * 2, designH * 2, true);
        juce::Graphics g (staticLayer);
        g.addTransform (juce::AffineTransform::scale (2.0f));

        // panel and bar
        g.setGradientFill (juce::ColourGradient (pal::panelTop, 0.0f, (float) barH, pal::panelBottom, 0.0f, (float) designH, false));
        g.fillAll();
        g.setColour (pal::bar);
        g.fillRect (0, 0, designW, barH);

        // seams: between the columns, and above the footer
        auto seamV = [&] (int sx)
        {
            g.setColour (pal::seamDark);
            g.fillRect (sx, barH, 1, designH - barH - footH);
            g.setColour (pal::seamLight);
            g.fillRect (sx + 1, barH, 1, designH - barH - footH);
        };
        seamV (colW);
        seamV (designW - colW);
        g.setColour (pal::seamDark);
        g.fillRect (0, designH - footH, designW, 1);
        g.setColour (pal::seamLight);
        g.fillRect (0, designH - footH + 1, designW, 1);

        // wordmark: BRECHT in white, BLEED in the accent, then the descriptor
        const auto wf = font (21.0f, true, 0.28f);
        const juce::String w1 = "BRECHT ", w2 = "BLEED";
        const float x1 = 24.0f, x2 = x1 + juce::GlyphArrangement::getStringWidth (wf, w1);
        const float x3 = x2 + juce::GlyphArrangement::getStringWidth (wf, w2) + 18.0f;
        g.setFont (wf);
        g.setColour (juce::Colours::white);
        g.drawText (w1, juce::Rectangle<float> (x1, 0.0f, x2 - x1 + 10.0f, (float) barH), juce::Justification::centredLeft);
        g.setColour (pal::accent);
        g.drawText (w2, juce::Rectangle<float> (x2, 0.0f, x3 - x2, (float) barH), juce::Justification::centredLeft);
        g.setFont (font (10.5f, false, 0.2f));
        g.setColour (juce::Colours::white.withAlpha (0.4f));
        g.drawText ("TAPE LOSS", juce::Rectangle<float> (x3, 1.0f, 200.0f, (float) barH), juce::Justification::centredLeft);

        // recessed well for the orb
        const auto wr = wellArea().toFloat();
        g.setColour (juce::Colour (0xff15171c));
        g.fillRoundedRectangle (wr, 22.0f);
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xa0000000), wr.getTopLeft(), juce::Colour (0x1affffff), wr.getBottomRight(), false));
        g.drawRoundedRectangle (wr.reduced (1.0f), 22.0f, 2.0f);
        g.setGradientFill (juce::ColourGradient (juce::Colour (0x50000000), wr.getCentreX(), wr.getY(),
                                                 juce::Colours::transparentBlack, wr.getCentreX(), wr.getY() + 34.0f, false));
        g.fillRoundedRectangle (wr.reduced (2.0f), 22.0f);

        // knob names
        const char* names[2][4] = { { "SATURATE", "MODEL", "NOISE", "BLEND" }, { "WOW", "FLUTTER", "FAILURE", "OUTPUT" } };
        g.setColour (pal::ink);
        for (int side = 0; side < 2; ++side)
        {
            const auto cells = columnCells (side);
            for (int i = 0; i < 4; ++i)
            {
                const bool large = i == 0;
                g.setFont (font (large ? 13.0f : 11.5f, true));
                g.drawText (names[side][i], knobStack (cells[(size_t) i], large).withHeight (large ? largeNameH : smallNameH),
                            juce::Justification::centred);
            }
        }
    }

    // ---- live parts -------------------------------------------------------------------------------

    // 30 Hz: feeds the orb and spectrum, and refreshes the footer at 10 Hz.
    void timerCallback() override
    {
        auto& e = proc.engine;

        // output level for the glow: -60..-6 dB to 0..1, instant rise and a VU-like fall
        const float db = juce::jmax (e.outLevelDb[0].load(), e.outLevelDb[1].load());
        const float target = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 54.0f);
        level = target > level ? target : level * 0.92f + target * 0.08f;

        const int m = currentModel();
        if (m != lastModel)
        {
            lastModel = m;
            spectrum.setModel (tape::models[m]);
        }

        const float colourT = 1.0f - (float) saturate.getValue(); // clean = cool, driven = warm
        Orb::State s;
        s.level = level;
        s.second = e.wowMeter.load();
        s.rings[0] = e.flutterMeter.load();
        s.rings[1] = e.wowMeter.load();
        s.rings[2] = e.failureMeter.load();
        s.colourT = colourT;
        s.value = juce::String (juce::roundToInt (saturate.getValue() * 100.0)) + "%";
        s.model = tape::models[m].name;
        orb.show (s);

        spectrum.setColourT (colourT);
        spectrum.tick (proc.inScope, proc.outScope, proc.getSampleRate());

        peak = juce::jmax (e.outPeak.load(), peak * 0.93f);
        if (++tick % 3 == 0)
        {
            const juce::String gain = match.getToggleState() ? signedDb (e.matchGainDb.load()) : juce::String ("OFF");
            const juce::String pk = peak > 3.0e-5f ? signedDb (juce::Decibels::gainToDecibels (peak)) : juce::String ("-INF");
            const auto text = "AUTO GAIN " + gain + "   PEAK " + pk;
            if (text != footerText)
            {
                footerText = text;
                repaint (footerArea());
            }
        }

        if (bypass.getToggleState() != lastBypass)
        {
            lastBypass = bypass.getToggleState();
            repaint();
        }
    }

    static juce::String signedDb (float v) { return juce::String (v >= 0.0f ? "+" : "") + juce::String (v, 1) + " dB"; }
    int currentModel() const { return juce::jlimit (0, tape::numModels - 1, (int) model.getValue()); }

    void setupKnob (juce::Slider& s, const char* id)
    {
        auto& param = *proc.apvts.getParameter (id);
        s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        s.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
        s.setMouseDragSensitivity (220);
        addAndMakeVisible (s);
        attachments.push_back (std::make_unique<juce::SliderParameterAttachment> (param, s));
        s.setDoubleClickReturnValue (true, param.convertFrom0to1 (param.getDefaultValue())); // double-click resets
    }

    void setupPill (juce::ToggleButton& b, const char* id, const char* text)
    {
        b.setButtonText (text);
        b.setMouseCursor (juce::MouseCursor::PointingHandCursor);
        addAndMakeVisible (b);
        buttonAttachments.push_back (std::make_unique<juce::ButtonParameterAttachment> (*proc.apvts.getParameter (id), b));
    }

    TapeProcessor& proc;
    BrechtLookAndFeel laf;
    juce::Image staticLayer;

    juce::Slider saturate, model, noise, blend, wow, flutter, failure, output;
    juce::ToggleButton hot, cyber, spread, match, bypass;
    Orb orb;
    Spectrum spectrum;

    float level = 0.0f, peak = 0.0f;
    int lastModel = -1;
    juce::uint32 tick = 0;
    bool lastBypass = false;
    juce::String footerText;

    // keep the controls and the plugin parameters in sync (both directions, and with host automation)
    std::vector<std::unique_ptr<juce::SliderParameterAttachment>> attachments;
    std::vector<std::unique_ptr<juce::ButtonParameterAttachment>> buttonAttachments;
};

// The editor itself only hosts the content and keeps the window at the design aspect ratio.
TapeEditor::TapeEditor (TapeProcessor& p)
    : AudioProcessorEditor (&p), content (std::make_unique<Content> (p))
{
    addAndMakeVisible (*content);
    content->setBounds (0, 0, designW, designH);

    setResizable (true, true);
    setResizeLimits (600, 387, 1800, 1160);
    getConstrainer()->setFixedAspectRatio ((double) designW / (double) designH);
    setSize (designW, designH);
}

TapeEditor::~TapeEditor() = default;

void TapeEditor::resized()
{
    content->setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) designW));
}
