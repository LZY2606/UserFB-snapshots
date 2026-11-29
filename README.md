## AUDIO-RESAMPLER

Audio Resampling Engine & Command-Line Tool

Copyright (c) 2026 David Bryant.

All Rights Reserved.

Distributed under the [BSD Software License](https://github.com/dbry/audio-resampler/blob/master/license.txt).

## What is this?

This is a simple audio resampler, written entirely in C and specifically targeting embedded systems. It
provides fine control over both the CPU load and memory footprint so it can be easily adapted to a wide
range of hardware (e.g., ESP32 to high-end ARM). It is also well suited for ASRC (asynchronous sample rate
converter) applications because it allows the resample ratio to be modified continuously and provides a
function to query the exact phase position of the resampler (required in the feedback loop of an ASRC).
The latest version has optimizations to improve speed and accuracy when performing fixed-ratio conversions,
and also supports multithreading for stereo and multichannel files, and has options for 32-bit or 64-bit
data paths.

The package includes a command-line program (**ART**) to experiment with the resampler and serve as example
code for the engine API. The resampling and filtering code works with only 32-bit float audio data, however
there is also code provided to convert to and from integer audio samples. The decimation includes several
configurable options for dither and noise-shaping, including strong ATH filters tailored for popular
sampling rates.

**ART** works with Microsoft WAV files and includes four quality presets that set the number and size of
the sinc filters and serve as a starting point for experimentation:

Preset|Number of sinc filters|Number of taps per filter|RAM use (stereo)
------|----------------------|-------------------------|----------------
-1    |       48             |            48           | 16 Kbytes
-2    |      320             |           156           | 219 Kbytes
-3    |      380             |           380           | 620 Kbytes
-4    |      988             |           988           | 3956 Kbytes

Preset **-3** is the default and is a reasonable compromise for high-quality resampling on a PC. Presets **-1**
and **-2** are more suited for realtime use on embedded systems and **-4** represents the highest quality
available for this tool.

[Infinite Wave](https://infinitewave.ca/) had a very useful site comparing the audio performance of various sample
rate converters but for political reasons is no longer available to viewers in the USA, so I unfortunately can no
longer recommend it. [Hydrogen Audio](https://src.hydrogenaudio.org/) has a new sample rate converter page that
includes **ART**, both the stand-alone version from here and the
[version incorporated into a foobar2000 component](https://www.foobar2000.org/components/view/foo_dsp_art_resampler).

**ART** supports integer samples from 4-bits to 24-bits, as well as 32-bit floating-point samples. Any
number of channels are supported. Normally the output bitdepth is set to the same as the input file, however
this can be forced to one of the other supported bitdepths with the **-o** option. The 64-bit version
**ART64** also can import and export 64-bit float audio.

Both the resampling and filter engines are endian-safe and the command-line program is endian-aware
(although, of course, WAV files are always little-endian).

## Technical Description

The resampler uses windowed sinc interpolation filters. A configurable number of filters are generated on
initialization representing subdivisions of the unit circle. Normally, the output sample value is calculated
by convolving the input samples (the required history is stored in the resampler) with the two sinc filters
on either side of the desired phase angle, and then linear interpolating to get the precise result. If it is
known that there will always be an exact sinc filter (or there's enough room for many filters) then the
interpolation can be skipped and only the nearest sinc filter is used.

The sinc filters are generated with either Hann or Blackman-Harris (4 term) windowing functions. The
Blackman-Harris is usually the best choice (and the default in the CLI) because it has very good stopband
(side-lobe) rejection. However, in some situations (e.g., short filters) the Hann window might be better
because it has a sharper transition (this is controlled in the CLI with the **-b** and **-h** options).

For upsampling or simple resampling operations the sinc filters preserve the original waveform (i.e., they
are purely interpolative). However, for downsampling applications this is not sufficient because aliasing
occurs if content at the old sampling rate moves above the Nyquist frequency of the new sampling rate. For
these cases the sinc filters are constructed with an implicit lowpass, and this lowpass frequency is
optimized for the length of the interpolation filters (i.e., longer filters allow the lowpass to be closer
to the Nyquist frequency). This is also available for upsampling if desired to eliminate frequencies close
to the Nyquist frequency of the input and reduce aliasing further at the expense of some HF loss (e.g., it
might be desirable to set a lowpass of 20 kHz when resampling up from 44.1 kHz even though it's not
strictly required). The lowpass option is enabled with the **-l** option in the CLI).

It is sometimes desirable to reduce aliasing further with lowpass filters either before downsampling
or after upsampling as this can be more efficient than increasing the length of the sinc filters. This is
enabled with the **-p** option in the CLI and implements a cascaded pair of 2nd-order biquads. Note that
unlike the sinc filters, these filters are not linear-phase and will introduce group delay.

For **version 0.3** the decimation code has been moved from the command-line program into its own module
and header file (decimator.[ch]) so that it can be utilized by other applications. Also, the dither and
noise-shaping are now configurable and the noise-shaping defaults to strong ATH filters for popular
sampling rates based on [this excellent guide](https://wiki.hydrogenaud.io/index.php?title=Noise_shaping).

For **version 0.4** the demo now allows for time stretching / pitch modification provided by a version of
my [audio-stretch](https://github.com/dbry/audio-stretch) library adapted to work with 32-bit float audio.
This is invoked with three new options, which are differentiated from previous options by being long form:
**--pitch**, **--tempo** and **--duration**. Note that this is only available with mono and stereo files
(not multichannel) and may not work at extreme sampling rates. Also be aware that this effect can generate
**very audible and annoying artifacts**, especially when used with large stretch ratios or with highly
polyphonic source material. This is in contrast to the regular resampling operation that is intended
to be completely transparent.

**Version 0.5** has a new initialization API targeting fixed-ratio sample rate conversions (i.e., converting
from one specific rate to another). This involves determining whether a specific reduced number of sinc
filters can perform the resampling directly without interpolations. If possible, this reduces the memory
required for the filters, doubles the performance, and increases the numeric accuracy of the calculations.
Since this API has access to the actual sample rates, it can also automatically select the ideal lowpass
for downsampling operations. Optional multithreading has been implemented to further improve the speed of
stereo and multichannel conversions, and a new benchmarking tool has been added.
 
**Version 0.6** includes endpoint extrapolation that eliminates or reduces the glitches that can occur
when consecutive files that contain audio all the way to the endpoints (i.e., gapless) are resampled
separately and then rejoined. To accommodate this, a new method is provided to "flush" the resampler
to align the output with the input (this used to be done by sending zeros to the resampler when done,
but obviously that can no longer work). Provisions were also added to the **ARTEST** tool to verify the
extrapolation. The presets were adjusted (most for higher quality) and a new option for performing the
convolution with extended precision math (doubles instead of floats) was added that can provide several
dB of improved quality (although this could be significantly slower on some platforms.

**Version 0.7** allows the data path width to be configured to 64-bits. This is perhaps not appropriate
for embedded systems as it doubles the memory requirement of the resampler and can, depending on the
platform, adversely affect performance. However, it improves the resampling quality somewhat and allows
for 64-bit float input and output (in fact, it requires it). The included makefile builds both versions,
and developers need only add -DPATH_WIDTH=64 to the compile configuration to enable this. There was also
a minor change to the sinc filter generation code that fixed an issue where the number of samples passed
in for each call affected the resampling results when doing fixed-ratio conversions, and this fix also
improved the resampling quality slightly.

## Building

A very simple Makefile is provided for building both the standard 32-bit and the 64-bit versions of the
**ART** command-line tool and the **ARTEST** benchmarking tool. It is hardcoded for an optimized build on
Intel PCs using gcc, but can easily be edited for other architectures.

The "help" display from the command-line app:

```
 ART  Audio Resampling Tool  32-bit Version 0.7
 Copyright (c) 2006 - 2026 David Bryant.

 Usage:     ART [-options] infile.wav outfile.wav

 Options:  -1|2|3|4    = quality presets, default = 3
           -r<Hz>      = resample to specified rate in Hz
                           (follow rate with 'k' for kHz)
           -g<dB>      = apply gain (default = 0 dB)
           -s<degrees> = add specified phase shift (+/-360 degrees)
           -l<Hz>      = specify alternate lowpass frequency in Hz
                           (follow freq with 'k' for kHz)
           -f<num>     = number of sinc filters (1-1024)
           -t<num>     = number of sinc taps (4-1024, multiples of 4)
           -o<bits>    = change output file bitdepth (4-24, or 32)
           -d<sel>     = override default dither (which is HP tpdf):
                           sel = 0 for no dither
                           sel = 1 for flat tpdf dither
                           sel = 2 for LP tpdf dither
           -n<sel>     = override default noise-shaping (which is ATH)
                           sel = 0 for no noise-shaping
                           sel = 1 for 1st-order shaping
                           sel = 2 for 2nd-order shaping
                           sel = 3 for 3rd-order shaping
           -a          = allpass sinc (no lowpass, even downsampling)
           -b          = Blackman-Harris windowing (best stopband)
           -h          = Hann windowing (fastest transition)
           -m          = use multithreading on stereo & multichannel files
           -e          = extended math resolution for convolution (slow)
           -p          = pre/post filtering (cascaded biquads)
           -q          = quiet mode (display errors only)
           -v          = verbose (display lots of info)
           -x          = do NOT extrapolate audio samples at endpoints
           -y          = overwrite outfile if it exists

           Using any of the following options will invoke the audio-stretch
           functionality that, unlike regular resampling, can result in very
           audible and annoying artifacts, especially when used with large
           stretch ratios or with highly polyphonic source material. Also,
           these only work with mono or stereo audio (not multichannel).

           --pitch=<cents>   = set pitch shift in cents (+/-2400)
           --tempo=<ratio>   = set tempo ratio (0.25x - 4.0x)
           --duration=<[+|-][[hh:]mm:]ss.ss> = set a target duration
                                 (absolute or +/-relative to source)

 Web:       Visit www.github.com/dbry/audio-resampler for latest version and info
```

## Caveats

- The resampling engine is a single C file, with another C file for the biquad filters (now 4th-order),
another for the decimation and one for the extrapolation. Don't expect the quality and performance of
more advanced libraries utilizing multi-stage filters, but also don't expect much difficulty integrating
it. The simplicity and flexibility of this code might make it appealing for many applications, especially
on limited-resource systems.
- In the command-line program, unknown RIFF chunk types are correctly parsed on input files, but are
*not* passed to the output file, and pipes are not supported.
- The command-line program is not very restrictive about the option parameters, so it's very easy to
get bad results or even crashes with crazy input.

## Clock-Tracking Bridge (servo ASRC)

When a capture device and a playback device run from independent sample clocks, their nominal rates
are only approximately equal. The clock bridge (`task_src/clock_bridge.[ch]`) wraps the unchanged
sinc FIR loop with a feedback servo that continuously trims the conversion speed from paired hardware
frame-counter observations. The original fixed-ratio API (`resampleProcess()` and
`resampleProcessInterleaved()`) is untouched; when the servo hook is unused the new processing entry
points are bit-identical to those functions.

An observation is a triple `(k, s, p)`: `k` is the absolute output frame number (counted from
creation) before which the event must take effect, and `s` and `p` are the capture and playback
cumulative frame counters read at the same instant. Counters may start near `2^60`: differences are
always taken in the integer domain first and only the differences become doubles, so large absolute
counters are never folded into a floating-point position.

Up to 64 events may be queued ahead. After an event becomes effective it joins a window of at most
the eight most recent observations; an ordinary least-squares fit of `s` against `p` *with an
intercept* produces a slope that is clamped to `q0 * [0.998, 1.002]` to form the target `T`
(`q0 = Fs/Fd`; with fewer than two pairs the target is `q0`). Evicting the oldest pair reselects an
integer base for the fit. All queues, the window and the estimator workspace are bounded.

For each frame that is actually produced, the bridge applies that frame's events, runs the original
FIR convolution at the nominal position `U_k` (the resampler keeps its half-tap startup delay,
coefficient interpolation and convolution order), then applies

```
q_next = q + clamp((T - q) / 64, -q0*1e-6, +q0*1e-6)
U_next = U_k + q_next
```

with `U_0 = 0`. The integer and fractional parts of `U` are stored separately, so the large integer
is never accumulated inside a double. Only frames that are really produced consume events, window
slots or servo steps; zero output capacity or insufficient history never applies a pending event,
and output may continue from stored history with no further input while the history lasts. There is
no EOF/flush step — append explicit zero frames to drain the tail.

Supported configuration: `PATH_WIDTH=64`, 1–8 channels, integer nominal rates from 8000 to 192000
with `Fs/Fd` in `[0.25, 4]`, and an event capacity from 1 to 64. The lowpass is fixed at creation to
`min(1, Fd / (Fs * 1.002))` and the coefficient table is never rebuilt. The standard 32-bit and
64-bit fixed-ratio conversions keep working exactly as before.

The public entry points are: create, submit an observation, planar and interleaved processing,
status query, reset and free. A complete, device-free example (the hardware counters are simulated
in software) is in `probes/clock_bridge_example.c`:

```c
#include "clock_bridge.h"
#include <stdio.h>

#define CHANNELS 2
#define FS       48000
#define FD       44100

int main (void)
{
    ClockBridgeFilterConfig cfg = { 32, 16, SUBSAMPLE_INTERPOLATE | BLACKMAN_HARRIS };
    ClockBridge *cb = clock_bridge_create (CHANNELS, FS, FD, &cfg, 32);
    if (!cb) return 1;

    /* counters are allowed to start near 2^60; only integer differences are used */
    uint64_t s = (UINT64_C (1) << 60) + 1000;
    uint64_t p = (UINT64_C (1) << 60) + 200;

    artsample_t in [97 * CHANNELS], out [89 * CHANNELS];

    for (int fed = 0; fed < 4096; ) {
        int n = 4096 - fed;
        if (n > 97) n = 97;

        for (int i = 0; i < n; ++i) {                 /* synthesize a stereo block */
            long m = fed + i;
            artsample_t v = (artsample_t) (0.4 * sin (0.05 * m) + 0.2 * cos (0.013 * m));
            in [i * CHANNELS]     = v;
            in [i * CHANNELS + 1] = -v;
        }

        p += (uint64_t) (n * 97);                     /* simulated playback counter */
        s += (uint64_t) ((n * 97) * ((double) FS / FD) * 1.0004);   /* capture, slight drift */

        ClockBridgeStatus st;
        clock_bridge_query (cb, &st);
        ClockBridgeEvent ev = { st.output_frames + 64, s, p };   /* effective 64 frames ahead */
        if (clock_bridge_submit (cb, &ev) != CLOCK_BRIDGE_OK) return 1;

        ResampleResult r = clock_bridge_process_interleaved (cb, in, n, out, 89);
        fed += r.input_used;
    }

    ClockBridgeStatus st;
    clock_bridge_query (cb, &st);
    printf ("frames=%llu U=%llu+%.6f q=%.9f T=%.9f window=%d\n",
            (unsigned long long) st.output_frames,
            (unsigned long long) st.position_integer, st.position_fraction,
            st.q, st.target, st.window_size);

    clock_bridge_reset (cb);     /* clear history, events and window; back to q0, U = 0 */
    clock_bridge_free (cb);
    return 0;
}
```

Build and run it without any audio hardware:

```
cc -std=c99 -O2 -DPATH_WIDTH=64 -I. -Itask_src \
   probes/clock_bridge_example.c resampler.c task_src/clock_bridge.c -lm -o cb_example
./cb_example
```

The task test suite (clock, audio and streaming groups) is built and run with:

```
bash task_support/run.sh target
```

and the original raw-ratio probe still builds with `bash task_support/run.sh baseline`.
