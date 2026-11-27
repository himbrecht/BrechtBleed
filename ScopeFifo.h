// Lock-free hand-off of a mono mix from the audio thread to the GUI, for the spectrum display.
// The audio thread never waits: if the GUI is not reading, new samples are simply dropped.
#pragma once

#include <juce_core/juce_core.h>
#include <vector>

class ScopeFifo
{
public:
    // Audio thread. Mixes the channels to mono and queues them.
    void push (const float* const* channels, int numChannels, int numSamples)
    {
        if (numChannels <= 0 || numSamples <= 0)
            return;

        int s1, n1, s2, n2;
        fifo.prepareToWrite (numSamples, s1, n1, s2, n2);
        const float g = 1.0f / (float) numChannels;
        auto copy = [&] (int dst, int src, int n)
        {
            for (int i = 0; i < n; ++i)
            {
                float v = 0.0f;
                for (int c = 0; c < numChannels; ++c)
                    v += channels[c][src + i];
                buffer[(size_t) (dst + i)] = v * g;
            }
        };
        copy (s1, 0, n1);
        copy (s2, n1, n2);
        fifo.finishedWrite (n1 + n2);
    }

    // GUI thread. Appends everything queued to a circular buffer (whose size must be a power of two)
    // and returns how many samples arrived.
    int pullInto (std::vector<float>& ring, int& writePos)
    {
        int s1, n1, s2, n2;
        fifo.prepareToRead (fifo.getNumReady(), s1, n1, s2, n2);
        const int mask = (int) ring.size() - 1;
        auto take = [&] (int start, int n)
        {
            for (int i = 0; i < n; ++i)
            {
                ring[(size_t) writePos] = buffer[(size_t) (start + i)];
                writePos = (writePos + 1) & mask;
            }
        };
        take (s1, n1);
        take (s2, n2);
        fifo.finishedRead (n1 + n2);
        return n1 + n2;
    }

private:
    static constexpr int size = 1 << 15; // about 0.7 s at 48 kHz
    juce::AbstractFifo fifo { size };
    std::vector<float> buffer = std::vector<float> ((size_t) size, 0.0f);
};
