# Signalsmith Stretch: C++ pitch/time library

This is a C++11 library for pitch and time stretching, using the final approach from the ADC22 presentation [Four Ways To Write A Pitch-Shifter](https://www.youtube.com/watch?v=fJUmmcGKZMI).

It can handle a wide-range of pitch-shifts (multiple octaves) but time-stretching sounds best for more modest changes (between 0.75x and 1.5x).  There are some audio examples and an interactive web demo on the [main project page](https://signalsmith-audio.co.uk/code/stretch/).

## How to use it

Just include `signalsmith-stretch.h` where needed:

```cpp
#include "signalsmith-stretch.h"

signalsmith::stretch::SignalsmithStretch<float> stretch;
```

### Configuring

The easiest way to configure is a `.preset???()` method:

```cpp
stretch.presetDefault(channels, sampleRate);
stretch.presetCheaper(channels, sampleRate);
```

If you want to try out different block sizes for yourself. you can use `.configure()` manually:

```cpp
stretch.configure(channels, blockSamples, intervalSamples);

// query the current configuration
int block = stretch.blockSamples();
int interval = stretch.intervalSamples();
```

### Processing and resetting

To process a block, call `.process()`:

```cpp
float **inputBuffers, **outputBuffers;
int inputSamples, outputSamples;
stretch.process(inputBuffers, inputSamples, outputBuffers, outputSamples);
```

The input/output buffers cannot be the same, but they can be any type where `buffer[channel][index]` gives you a sample.  This might be `float **` or a `double **` or some custom object (e.g. providing access to an interleaved buffer), regardless of what sample-type the stretcher is using internally.

To clear the internal buffers:

```cpp
stretch.reset();
```

### Pitch-shifting

```cpp
stretch.setTransposeFactor(2); // up one octave

stretch.setTransposeSemitones(12); // also one octave
```

You can set a "tonality limit", which uses a non-linear frequency map to preserve a bit more of the timbre:

```cpp
stretch.setTransposeSemitones(4, 8000/sampleRate);
```

Alternatively, you can set a custom frequency map, mapping input frequencies to output frequencies (both normalised against the sample-rate): 

```cpp
stretch.setFreqMap([](float inputFreq) {
	return inputFreq*2; // up one octave
});
```

### Time-stretching

To get a time-stretch, hand differently-sized input/output buffers to .process(). There's no maximum block size for either input or output.

Since the buffer lengths (inputSamples and outputSamples above) are integers, it's up to you to make sure that the block lengths average out to the ratio you want over time.

### Latency

Latency is particularly ambiguous for a time-stretching effect. We report the latency in two halves:

```cpp
int inputLatency = stretch.inputLatency();
int outputLatency = stretch.outputLatency();
```

You should be supplying input samples slightly ahead of the processing time (which is where changes to pitch-shift or stretch rate will be centred), and you'll receive output samples slightly behind that processing time.

### Split computation

All of the `.preset???()` and `.configure()` methods have an optional `splitComputation` flag.  When enabled, this introduces one extra interval of output latency, and uses this to spread the computation out more evenly.

Without this (as is common for spectral processing) the library will occasionally do a bunch of computation all at once, to compute the next spectral block of audio.  This is often fine, when audio's being processed across multiple threads with a decent amount of buffering (like mixing in a DAW), but if you're in a stricter situation then this flag might help. 

#### Automation

To follow pitch/time automation accurately, you should give it automation values from the current processing time (`.outputLatency()` samples ahead of the output), and feed it input from `.inputLatency()` samples ahead of the current processing time.

### Seeking and starting

You can use `.seek()` which lets you move around the input audio, by providing a bunch of input samples.  You should ideally provide at least (one block-length + one interval) of input data:

```cpp
stretch.seek(inputBuffers, inputSamples, playbackRateHint);
```

At the very start of playback (or after a `.reset()`), the current processing time is `.inputLatency()` samples *before* the first input samples you give it.  You therefore might want to call `.seek()` to provide the first `inputSamples = stretch.inputLatency()` samples of input, so that the processing time matches the start of the input (meaning your pre-roll output is only `.outputLatency()` samples long).

### Ending

If you're processing a fixed-length sound (instead of an infinite stream), you'll reach the end of your input, but still have some pending output.  You should first make sure the processing time gets to the end, by passing an additional `.inputLatency()` samples of silence to `.process()` (similar to using `.seek()` at the beginning).

You can then read the final part of the output using `.flush()`.  It's recommended to read at least `.outputLatency()` samples of output:

```cpp
stretch.flush(outputBuffers, outputSamples);
``` 

Using `.seek()`/`.flush()` like this, you can perform an exact time-stretch on a fixed-length sound, and your result will have `.outputLatency()` of pre-roll.

### Formant compensation

```cpp
stretch.setFormantFactor(1.2); // up ~3 semitones

stretch.setTransposeSemitones(3);
```

Both of those methods both have an optional `compensatePitch` flag.  Enabling this adjust for the pitch-shift (or non-linear map) when correcting/shifting formants.

The formant correction is not a sharp as monophonic algorithms (such such as PSOLA).  It also needs you to give it a rough estimate of fundamental frequency (relative to Nyquist):

```cpp
// if 200Hz is the middle-register of the instrument
stretch.setFormantBase(200/sampleRate);
```

### Monophonic auto-tune

For a single-voice (monophonic) signal you can let the library track the
fundamental, decide voiced/unvoiced, and snap each analysis window to a musical
scale, while the existing phase vocoder still produces the sound:

```cpp
// Low 12 bits: bit 0 = C ... bit 11 = B. At least one class must be set,
// and all bits above bit 11 must be clear.
unsigned pitchClasses = 0x1 | (1u << 2) | (1u << 4); // C, D, E
bool ok = stretch.setAutoTune(/*sampleRate*/ 48000, pitchClasses, /*concertA*/ 440);
```

`setAutoTune()` returns `false` (without changing the current configuration)
when:

* the sample rate is not 48 kHz,
* the number of channels is not 1 or 2,
* `pitchClasses` is empty, has any bit above bit 11 set,
* `concertA` is not a finite value in `[400, 480]`,
* or the stretcher is not configured with a 2048-sample block and 256-sample interval.

While enabled, call `process()` with equal-length input and output.  Manual
transpose is forced to 1× and any custom frequency map is removed.  Allowed
targets are MIDI notes 45–81 whose pitch class is enabled; each target
frequency is `concertA * 2^((midi-69)/12)`.

The first voiced window picks the nearest allowed note (an exactly
equidistant pitch picks the lower note).  A held note only changes once the
pitch crosses the logarithmic midpoint to an adjacent allowed note *plus
another 20 cents*, so ordinary vibrato cannot make the target jitter.  The
per-window multiplier is `targetFrequency / detectedFundamental`, applied to
that same analysis window — it is never updated per host `process()` call.
Silence below a 1e-6 level and fixed-seed white noise are treated as
unvoiced; after 4096 consecutive unvoiced samples the held note is released
(the reported target becomes -1 and the multiplier returns to 1), so one
phrase cannot control the next.

`disableAutoTune()` returns to the original manual path.  Calling
`setTransposeFactor()`/`setFreqMap()` also leaves auto mode, and with auto
mode off the output is identical to the unmodified library.

#### Analysis-decision callback

A read-only callback reports one decision per actual analysis window, counted
from the most recent `reset()`/`seek()`/re-`configure()`:

```cpp
struct AutoTuneDecision {
    long long inputSample; // centre of the analysis window, in input samples
    bool voiced;           // a monophonic pitch was detected
    double detectedFreq;   // tracked fundamental (Hz), 0 when unvoiced
    int targetMidi;        // snapped note (45..81), -1 when unvoiced
    double multiplier;     // multiplier applied to this window (1 when unvoiced)
};
stretch.setAutoTuneCallback([](const AutoTuneDecision &d) {
    // read-only: do not modify the stretcher from here
});
```

With `splitComputation` enabled, a window's computation is spread over later
output samples, but each window still produces exactly one decision belonging
to that window — you never receive another window's decision early.

#### Auto-tune latency

Auto-tune adds **no** latency beyond the existing
`inputLatency()`/`outputLatency()` reports and buffers no whole audio segment.
It uses the same 2048-sample analysis window; internally a denser,
zero-padded FFT improves frequency resolution without changing the window
length or the reported latency (enabling `splitComputation` still adds exactly
one 256-sample interval of output latency, as in manual mode).  The pitch
tracker keeps only the previous window's spectrum, not extra audio.

## Compiling

⚠️ This has mostly been tested with AppleClang (Mac), and MSVC (Windows).  We aim to support other compilers though, so please get in touch if you have any problems.

Enabling `-ffast-math` (or equivalent) is fine, unless you're using Apple Clang 16.0.0 (in which case it will deliberately break, because that version generates incorrect SIMD code).

The algorithm has a lot of number-crunching, so Debug builds are much slower (up to 10x).  If possible, you might want to enable optimisation where Stretch is used, even in Debug builds.

### Dependencies and `#define`s

This uses the [Signalsmith Linear](https://github.com/Signalsmith-Audio/linear) library for FFTs and other speedups.  There are [flags]([Linear repo](https://github.com/Signalsmith-Audio/linear?tab=readme-ov-file#building)) to use faster FFT implementations (`SIGNALSMITH_USE_ACCELERATE`/`SIGNALSMITH_USE_IPP`/`SIGNALSMITH_USE_PFFFT`/`SIGNALSMITH_USE_PFFFT_DOUBLE`), and corresponding CMake options.

## License

Released under the [MIT License](LICENSE.txt) - get in touch if you need anything else.

## Other environments / languages

There's a Web Audio release in [`web/`](web/) (WASM/AudioWorklet), also available on [NPM](https://npmjs.com/package/signalsmith-stretch).  This has its own (higher-level) API, but the stretching algorithm will remain in-sync with the C++ library.

There's a [Python binding](https://pypi.org/project/python-stretch/) written/published by [Gregorio Andrea Giudici](https://github.com/gregogiudici/python-stretch).  This is used as the default pitch/time method in [Audiomentations](https://iver56.github.io/audiomentations/).

There's a [Rust wrapper](https://crates.io/crates/signalsmith-stretch) by [Colin Marc](https://github.com/colinmarc/signalsmith-stretch-rs).

## Thanks

We'd like to particularly thank the following people who sponsored specific features or improvements:

* **Future Audio Workshop**: chunked-computation mode
* **Jochem de Jong**: formant shifting/compensation
* **Metronaut**: web audio (JS/WASM) release
* **Daniel L Bowling** and the Stanford School of Medicine: web audio improvements

We're also grateful for the following community contributions:

* **Steve MacKinnon** for finding/resolving a bug in `.reset()`
