# Brecht Bleed

A tape-loss plugin for VST3 and Standalone (Windows), built with JUCE. It takes a clean signal and gives it the
character of a worn tape machine: saturation, wobbling pitch, hiss, dropouts and crinkles, with an automatic gain
control so you can turn it up without it getting louder.

![Brecht Bleed at its default settings](images/brecht-bleed-default.png)

*Default settings, Cassette model. The spectrum shows a synthetic test signal: the grey silhouette is the input, the
coloured curve is the output.*

![Hot, hysteresis and spread switched on](images/brecht-bleed-hot-hysteresis-spread.png)

*The same signal with HOT, HYST and SPREAD on.*

## Controls

| Control | What it does |
| --- | --- |
| **Saturate** | How hard the signal is driven into the tape. Also sets the spectrum colour, cool when clean and warm when driven. |
| **Model** | The machine voicing: Studio, Cassette, Chrome, VCR, Camcorder, Dictaphone or Toy. Each sets the tone (band limits, head bump, tilt), the bias, the hiss level and how unsteady the transport is. |
| **Noise** | Off, Hiss, or Hiss + Hum. The noise runs through the same moving tape path as the signal. |
| **Blend** | Dry/wet mix. |
| **Wow** | Slow pitch drift. |
| **Flutter** | Fast pitch wobble. |
| **Failure** | Random tape damage: dropouts, snags, crinkles and pops. |
| **Output** | Output level, -12 to +12 dB. |

Pills along the top bar:

| Pill | What it does |
| --- | --- |
| **HQ OFF / 2X / 4X** | Oversampling for the saturation stage. Click to cycle. OFF is the default. |
| **HYST** | Swaps the tanh saturation for a magnetic hysteresis model. It is capped at 2x oversampling, so 4X is skipped while it is on. |
| **HOT** | Adds 9 dB of drive into the tape stage. |
| **CYBER** | Sample-rate reduction (an 11 kHz sample-and-hold). |
| **SPREAD** | Gives the two channels independent tape motion, with some width and auto-pan. |
| **AUTO GAIN** | Keeps the output loudness following the input loudness (up to 18 dB either way). |
| **BYPASS** | Crossfades to the dry signal. |

The centre display is a live spectrum of the input and output. Dotted lines mark the selected model's high-pass,
low-pass and head-bump frequencies. The three bars under the model name show how much wow, flutter and failure the tape
is applying at the moment. The footer shows the current auto-gain amount and the output peak.

The window has a fixed size (900 x 580).

## Source files

| File | Contents |
| --- | --- |
| `PluginProcessor.h/.cpp` | The JUCE processor: parameters, state, and the hand-off to the engine and the spectrum feed. |
| `TapeEngine.h/.cpp` | The audio engine: modulated delay line (wow, flutter, failure), noise, pre and de-emphasis, tape EQ, Spread, Cyber, blend, auto gain and bypass. |
| `SaturationStage.h` | The saturation stage built on the DSP Framework: tanh with antialiasing and optional oversampling, or the hysteresis model, with level calibration and click-free switching. |
| `ScopeFifo.h` | A lock-free buffer that carries audio from the audio thread to the spectrum display. |
| `PluginEditor.h/.cpp` | The interface, drawn entirely in code: knobs, pills, spectrum and motion bars. |
| `images/` | The screenshots used in this file. |

## Notes

- The oversampled modes add a small delay to the wet signal (30 samples at 2x, 35 at 4x). The plugin does not report
  this to the host.
- Hysteresis is the most expensive mode. With full-band noise, HOT and high Saturate at 2x it can use roughly 20 percent of
  one core on the development machine. At default settings it costs about 2 percent.
