// Brecht Bleed editor, in the Brecht house style: a dark, machined graphite panel where colour is kept for things
// that carry signal (lit knob ticks, the output spectrum and the LEDs). Everything is drawn in code.
//
// Layout (design size 900 x 580, scaled to the window):
//   top bar (52)     logo on the left; pills on the right: quality, hysteresis, hot, cyber, spread, auto gain, bypass
//   body             left column: SATURATE (hero) over MODEL / NOISE / BLEND
//                    centre:      the spectrum, filling a recessed glass well from the top bar to the footer
//                    right column: WOW over FLUTTER / FAILURE / OUTPUT
//   footer (32)      version on the left, live meters on the right
//
// Performance: the panel artwork is painted once into a cached image, the spectrum repaints only while there
// is something to show, and it stops analysing once the audio has stopped and its curves have fallen to the floor.
#include "PluginEditor.h"
#include <BinaryData.h>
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
// The signal palette: cool teal/blue when clean, warm magenta/amber when driven (it follows Saturate).
// Used for the output spectrum, the one place where colour carries the signal.
// ---------------------------------------------------------------------------------------------
juce::Colour lerpHsb (juce::Colour a, juce::Colour b, float t)
{
    float ha = a.getHue(), hb = b.getHue();
    if (std::abs (hb - ha) > 0.5f) // take the short way round the hue circle
        (hb > ha ? ha : hb) += 1.0f;
    float h = ha + (hb - ha) * t;
    h -= std::floor (h);
    return juce::Colour::fromHSV (h, a.getSaturation() + (b.getSaturation() - a.getSaturation()) * t,
                                  a.getBrightness() + (b.getBrightness() - a.getBrightness()) * t, 1.0f);
}
juce::Colour innerColour (float t) { return lerpHsb (juce::Colour (0xffff3d7f), juce::Colour (0xff00e5c3), t); }
juce::Colour outerColour (float t) { return lerpHsb (juce::Colour (0xffffb347), juce::Colour (0xff2f7bff), t); }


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
        modelName = juce::String (m.name).toUpperCase();
        hp = m.hp;
        lp = m.lp;
        bump = m.bumpHz;
        repaint();
    }

    // The tape's three motions (wow, flutter, failure), each 0..1, shown as small lit bars under the header.
    void setMotion (float wow, float flutter, float failure)
    {
        const float v[3] = { wow, flutter, failure };
        bool moved = false;
        for (int i = 0; i < 3; ++i)
        {
            moved = moved || std::abs (v[i] - motion[(size_t) i]) > 1.0e-3f;
            motion[(size_t) i] = v[i];
        }
        if (moved)
            repaint (motionStrip (getLocalBounds().toFloat()).getSmallestIntegerContainer());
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
        clip.addRoundedRectangle (r, 19.0f);
        g.reduceClipRegion (clip);

        g.setGradientFill (juce::ColourGradient (pal::glassTop, 0.0f, r.getY(), pal::glassBottom, 0.0f, r.getBottom(), false));
        g.fillRect (r);

        // the plot: a header strip above it for the model and the legend, a frequency axis below it
        const float padX = 16.0f, headH = titleH + motionH + 6.0f, axisH = 26.0f;
        const float top = r.getY() + headH, bottom = r.getBottom() - axisH;
        const auto plot = juce::Rectangle<float> (r.getX(), top, r.getWidth(), bottom - top);
        auto xOf = [&] (float f) { return r.getX() + r.getWidth() * std::log (f / loHz) / std::log (hiHz / loHz); };
        auto yOf = [&] (float db) { return top + (0.0f - db) / -floorDb * (bottom - top); };

        // grid: octave-ish verticals and a level line every 20 dB
        g.setColour (juce::Colour (0x0fffffff));
        for (float f : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
            g.fillRect (xOf (f), top, 1.0f, bottom - top);
        for (float db : { -20.0f, -40.0f, -60.0f, -80.0f })
            g.fillRect (r.getX(), yOf (db), r.getWidth(), 1.0f);

        // curves
        juce::Path inClosed, outOpen, outClosed;
        buildPath (shownIn, r, top, bottom, nullptr, &inClosed);
        buildPath (shownOut, r, top, bottom, &outOpen, &outClosed);

        g.setGradientFill (juce::ColourGradient (juce::Colour (0x40c8ced8), 0.0f, top, juce::Colour (0x06c8ced8), 0.0f, bottom, false));
        g.fillPath (inClosed);

        const auto inner = innerColour (colourT), outer = outerColour (colourT);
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
            g.setGradientFill (juce::ColourGradient (pal::glassBottom.withAlpha (0.0f), 0.0f, top + plot.getHeight() * 0.25f,
                                                     juce::Colour (0xf00a0b0e), 0.0f, bottom, false));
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

        // markers: the model's band edges in white, its head bump in the colour of the zone; labels sit just above the axis
        const float dashes[] = { 2.0f, 4.0f };
        g.setFont (font (10.0f));
        juce::Rectangle<float> used;
        auto marker = [&] (float f, juce::Colour col, const juce::String& text, bool labelLeft)
        {
            if (f <= loHz || f >= hiHz)
                return;
            const float x = xOf (f);
            g.setColour (col.withAlpha (0.4f));
            g.drawDashedLine ({ x, top, x, bottom }, dashes, 2, 1.0f);
            auto lab = labelLeft ? juce::Rectangle<float> (x - 84.0f, bottom - 18.0f, 80.0f, 12.0f)
                                 : juce::Rectangle<float> (x + 4.0f, bottom - 18.0f, 80.0f, 12.0f);
            if (lab.intersects (used))
                lab = lab.translated (0.0f, -14.0f);
            used = used.getUnion (lab);
            g.setColour (col.withAlpha (0.8f));
            g.drawText (text, lab, labelLeft ? juce::Justification::centredRight : juce::Justification::centredLeft);
        };
        marker (hp, juce::Colours::white, "HP " + hz (hp), false);
        marker (bump, outer, "BUMP " + hz (bump), false);
        marker (lp, juce::Colours::white, "LP " + hz (lp), true);

        // axis: a hairline, then frequency labels (clamped so the end ones stay inside the glass)
        g.setColour (juce::Colour (0x18ffffff));
        g.fillRect (r.getX(), bottom, r.getWidth(), 1.0f);
        g.setColour (juce::Colour (0x77ffffff));
        g.setFont (font (10.0f));
        const juce::Rectangle<float> axisRow (r.getX(), bottom + 1.0f, r.getWidth(), axisH - 1.0f);
        for (auto [f, label] : { std::pair<float, const char*> { 20.0f, "20" }, { 50.0f, "50" }, { 100.0f, "100" }, { 200.0f, "200" },
                                 { 500.0f, "500" }, { 1000.0f, "1k" }, { 2000.0f, "2k" }, { 5000.0f, "5k" }, { 10000.0f, "10k" } })
        {
            const float w = 30.0f;
            const float x = juce::jlimit (r.getX() + 8.0f, r.getRight() - 8.0f - w, xOf (f) - w * 0.5f);
            g.drawText (label, juce::Rectangle<float> (x, axisRow.getY(), w, axisRow.getHeight()), juce::Justification::centred);
        }

        // header: the model on the left, the legend on the right (input is the grey silhouette, output the lit curve)
        const auto head = juce::Rectangle<float> (r.getX() + padX, r.getY(), r.getWidth() - padX * 2.0f, titleH);
        g.setColour (pal::ink.withAlpha (0.85f));
        g.setFont (font (11.5f, true, 0.12f));
        g.drawText (modelName, head, juce::Justification::centredLeft);

        const float ly = head.getCentreY();
        float lx = head.getRight();
        g.setFont (font (10.0f));
        for (auto [text, isOut] : { std::pair<const char*, bool> { "OUT", true }, { "IN", false } })
        {
            const float tw = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), text);
            lx -= tw;
            g.setColour (pal::quiet);
            g.drawText (text, juce::Rectangle<float> (lx, ly - 7.0f, tw, 14.0f), juce::Justification::centredRight);
            lx -= 14.0f;
            if (isOut)
            {
                g.setGradientFill (juce::ColourGradient (inner, lx, ly, outer, lx + 10.0f, ly, false));
                g.fillRoundedRectangle (lx, ly - 1.5f, 10.0f, 3.0f, 1.5f);
            }
            else
            {
                g.setColour (juce::Colour (0xaac8ced8));
                g.fillRoundedRectangle (lx, ly - 1.5f, 10.0f, 3.0f, 1.5f);
            }
            lx -= 16.0f;
        }

        // motion strip: three cells (name, then a row of lit segments in the warm pair), a hairline below it
        {
            const auto strip = motionStrip (r);
            g.setColour (juce::Colour (0x14ffffff));
            g.fillRect (r.getX() + padX, strip.getBottom() + 3.0f, r.getWidth() - padX * 2.0f, 1.0f);

            const char* names[3] = { "WOW", "FLUTTER", "FAILURE" };
            const float cellW = strip.getWidth() / 3.0f, labelW = 44.0f, gap = 2.0f;
            const int segs = 8;
            g.setFont (font (9.5f, false, 0.08f));
            for (int i = 0; i < 3; ++i)
            {
                const auto cell = strip.withX (strip.getX() + cellW * (float) i).withWidth (cellW);
                g.setColour (pal::quiet);
                g.drawText (names[i], cell.withWidth (labelW), juce::Justification::centredLeft);

                const float x0 = cell.getX() + labelW, x1 = cell.getRight() - (i < 2 ? 10.0f : 0.0f);
                const float segW = (x1 - x0 - gap * (float) (segs - 1)) / (float) segs;
                const float lit = std::pow (juce::jlimit (0.0f, 1.0f, motion[(size_t) i]), 0.6f) * (float) segs; // a gentle curve so small motion still shows
                for (int k = 0; k < segs; ++k)
                {
                    const auto seg = juce::Rectangle<float> (x0 + (segW + gap) * (float) k, cell.getCentreY() - 3.0f, segW, 6.0f);
                    const float amount = juce::jlimit (0.0f, 1.0f, lit - (float) k);
                    const auto col = pal::tickLow.interpolatedWith (pal::tickHigh, (float) k / (float) (segs - 1));
                    if (amount > 0.0f)
                    {
                        g.setColour (col.withAlpha (0.20f * amount));
                        g.fillRoundedRectangle (seg.expanded (2.0f), 3.0f);
                    }
                    g.setColour (juce::Colours::white.withAlpha (0.10f));
                    g.fillRoundedRectangle (seg, 1.5f);
                    if (amount > 0.0f)
                    {
                        g.setColour (col.withAlpha (amount));
                        g.fillRoundedRectangle (seg, 1.5f);
                    }
                }
            }
        }
    }

private:
    static constexpr int order = 13, fftSize = 1 << order, numPoints = 160;
    static constexpr float loHz = 20.0f, hiHz = 20000.0f, floorDb = -90.0f;
    static constexpr float titleH = 36.0f, motionH = 24.0f; // the header: a title row, then the motion strip

    static juce::Rectangle<float> motionStrip (juce::Rectangle<float> r) { return { r.getX() + 16.0f, r.getY() + titleH, r.getWidth() - 32.0f, motionH }; }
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
    static void buildPath (const Curve& c, juce::Rectangle<float> r, float top, float bottom, juce::Path* open, juce::Path* closed)
    {
        auto pt = [&] (int k)
        {
            return juce::Point<float> (r.getX() + r.getWidth() * (float) k / (float) (numPoints - 1),
                                       top + -c[(size_t) k] / -floorDb * (bottom - top));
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
    juce::String modelName;
    std::array<float, 3> motion {};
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
        setupPill (hysteresis, "hysteresis", "HYST");

        // Quality cycles HQ OFF -> 2X -> 4X (it is a three-way choice, so it is a pill that cycles rather than a toggle).
        // The hysteresis model is capped at 2x, so 4X is skipped while it is on.
        quality.setClickingTogglesState (false);
        quality.setMouseCursor (juce::MouseCursor::PointingHandCursor);
        addAndMakeVisible (quality);
        quality.onClick = [this]
        {
            int next = (qualityValue + 1) % 3;
            if (hysteresis.getToggleState() && next == 2) next = 0;
            qualityAttach.setValueAsCompleteGesture ((float) next);
        };
        qualityAttach.sendInitialUpdate();
        hysteresis.onClick = [this]
        {
            if (hysteresis.getToggleState() && qualityValue == 2)
                qualityAttach.setValueAsCompleteGesture (1.0f);
        };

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
        for (auto [b, w] : { std::pair<juce::ToggleButton*, int> { &bypass, 88 }, { &match, 112 }, { &spread, 84 }, { &cyber, 76 },
                             { &hot, 62 }, { &hysteresis, 70 }, { &quality, 84 } })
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
        g.drawText ("V" + juce::String (JucePlugin_VersionString).upToLastOccurrenceOf (".", false, false), foot, juce::Justification::centredLeft);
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
    static juce::Rectangle<int> wellArea() { return centreArea(); }           // the recessed bezel
    static juce::Rectangle<int> displayArea() { return wellArea().reduced (3); } // the glass inside it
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

        // logo (reel glyph + BRECHT BLEED, transparent PNG from Assets/): as tall as the bar allows (48 px), or as the
        // space left of the pills allows
        const auto logo = juce::ImageCache::getFromMemory (BinaryData::logo_png, BinaryData::logo_pngSize);
        const float logoX = 14.0f, pillsLeft = (float) quality.getX() - 14.0f;
        const float aspect = (float) logo.getWidth() / (float) juce::jmax (1, logo.getHeight());
        const float logoH = juce::jmin (48.0f, (pillsLeft - logoX) / aspect);
        const juce::Rectangle<float> logoArea (logoX, ((float) barH - logoH) * 0.5f, logoH * aspect, logoH);
        g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
        g.setOpacity (1.0f); // images are drawn at the current colour's alpha, and the last colour was a faint seam
        g.drawImage (logo, logoArea);

        // recessed well for the spectrum glass
        const auto wr = wellArea().toFloat();
        g.setColour (juce::Colour (0xff15171c));
        g.fillRoundedRectangle (wr, 22.0f);
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xa0000000), wr.getTopLeft(), juce::Colour (0x1affffff), wr.getBottomRight(), false));
        g.drawRoundedRectangle (wr.reduced (1.0f), 22.0f, 2.0f);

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

    // 30 Hz: feeds the spectrum, and refreshes the footer at 10 Hz.
    void timerCallback() override
    {
        auto& e = proc.engine;

        const int m = currentModel();
        if (m != lastModel)
        {
            lastModel = m;
            spectrum.setModel (tape::models[m]);
        }

        const float colourT = 1.0f - (float) saturate.getValue(); // clean = cool, driven = warm

        // the motion meters jump around per block, so smooth them: quick to rise, slower to fall
        const float raw[3] = { e.wowMeter.load(), e.flutterMeter.load(), e.failureMeter.load() };
        for (int i = 0; i < 3; ++i)
            motion[(size_t) i] = raw[i] > motion[(size_t) i] ? motion[(size_t) i] + (raw[i] - motion[(size_t) i]) * 0.5f
                                                             : motion[(size_t) i] * 0.9f + raw[i] * 0.1f;
        spectrum.setMotion (motion[0], motion[1], motion[2]);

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
    juce::ToggleButton hot, cyber, spread, match, bypass, hysteresis, quality;
    int qualityValue = 0; // the Quality choice parameter: 0 = ADAA only, 1 = 2x, 2 = 4x
    juce::ParameterAttachment qualityAttach { *proc.apvts.getParameter ("quality"), [this] (float v)
    {
        qualityValue = juce::jlimit (0, 2, juce::roundToInt (v));
        static const char* names[] = { "HQ OFF", "HQ 2X", "HQ 4X" };
        quality.setButtonText (names[qualityValue]);
        quality.setToggleState (qualityValue > 0, juce::dontSendNotification); // the pill's LED is lit while oversampling
    } };
    Spectrum spectrum;

    float peak = 0.0f;
    std::array<float, 3> motion {};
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

    setResizable (false, false); // fixed size: the artwork is drawn for exactly this canvas
    setSize (designW, designH);
}

TapeEditor::~TapeEditor() = default;

void TapeEditor::resized()
{
    content->setTransform (juce::AffineTransform::scale ((float) getWidth() / (float) designW));
}
