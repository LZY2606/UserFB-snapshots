# ![Q-Logo](docs/modules/ROOT/images/q-logo-small.png) Audio DSP Library

[![CMake Build Matrix](https://github.com/cycfi/q/actions/workflows/build.yml/badge.svg?branch=develop)](https://github.com/cycfi/q/actions/workflows/build.yml)

[![Build, by platform and backend](https://cycfi.github.io/q/status/build.svg)](https://github.com/cycfi/q/actions)

## Introduction

<img src="docs/modules/ROOT/images/q.svg" alt="Q" width="120" align="left">is a cross-platform C++ library for Audio Digital Signal Processing. Aptly named after the "Q factor", a dimensionless parameter that describes the quality of a resonant circuit, the Q DSP Library is designed to be simple and elegant, as the simplicity of its name suggests, and efficient enough to run
on small microcontrollers.

Q leverages the power of modern C++ and efficient use of functional
programming techniques, especially function composition using fine-grained and reusable function objects (both stateless and stateful), to simplify complex DSP programming tasks without sacrificing readability.

Q is the host of some experimental Music related DSP facilities [the author](#jdeguzman) has accumulated over the years as part of research and development, and will continue to evolve to accommodate more facilities necessary for the fulfillment of various Music related projects.

The library is Open Source and released under the very liberal
[MIT License](https://opensource.org/licenses/MIT).

> **Status:** `master` tracks the latest stable release (currently v1.5.4). The next release, **v1.6**, is developed on `develop`, where the docs stay in sync as changes land. See [NEWS.md](NEWS.md) for what is new in each release.

![Dexter, an FM synthesizer built with QPlug](docs/modules/q_plug/images/q_plug/dexter-standalone.png)

*[Dexter](https://cycfi.github.io/q/q/v1.5/q_plug/tutorials/dexter.html), a high-fidelity Yamaha DX7 emulation, built with [QPlug](https://cycfi.github.io/q/q/v1.5/q_plug/index.html): a library for building audio plugins using the Cycfi [Elements](https://github.com/cycfi/elements) GUI library. QPlug is an optional library in the Q ecosystem.*

## Highlights

**Modern C++**

* [Type-Safe Units: 440_Hz, 10_ms, -6_dB](https://cycfi.github.io/q/q/v1.5/reference/units.html#_overview)
* [C++20 Concepts and Composable Function Objects](https://cycfi.github.io/q/q/v1.5/fundamentals.html#_function_objects)
* [Highly Reusable, Modular Building Blocks](https://cycfi.github.io/q/q/v1.5/reference/q_lib.html#_contents)
* [Header-Only DSP Core, No Third-Party Dependencies](#dependencies)
* [MIT License](LICENSE)

**Desktop to Microcontroller**

* [macOS, Windows and Linux](https://cycfi.github.io/q/q/v1.5/setup.html#_supported_platforms_and_compilers)
* [Microcontrollers with an FPU and a C++20 Compiler: Tested on STM32 with Arm GCC 12](https://cycfi.github.io/q/q/v1.5/microcontrollers.html)

**MIDI 2.0**

* [Full MIDI 2.0: UMP, Per-Note Expression, MPE, MIDI-CI](https://cycfi.github.io/q/q/v1.5/reference/midi.html#_overview)
* [MIDI 1.0 and 2.0 Translation, Both Ways](https://cycfi.github.io/q/q/v1.5/reference/midi/translation.html#_overview)
* [Conformance Tests, Clause by Clause: UMP, MIDI-CI, MPE](https://cycfi.github.io/q/q/v1.5/reference/midi/conformance.html#_against_the_specification_text)
* [Verified with the MIDI Association Workbench, Including Over USB on a Device Running Q Firmware](https://cycfi.github.io/q/q/v1.5/reference/midi/conformance.html#_over_usb)

**Signal Processing**

* [BACF Pitch Detection: Sub-Cent Accuracy](https://cycfi.github.io/q/q/v1.5/reference/pitch.html#_overview)
* [Signal Conditioning for Real Instruments](https://cycfi.github.io/q/q/v1.5/reference/misc/signal_conditioner.html#_overview)
* [Biquad Filters](https://cycfi.github.io/q/q/v1.5/reference/biquad.html#_overview)
* [Resonant Filters: State Variable, Moog and OTA Ladders](https://cycfi.github.io/q/q/v1.5/reference/resonant.html#_overview)
* [Virtual Analog Synthesis](https://cycfi.github.io/q/q/v1.5/reference/synth/va.html#_overview)
* [FM Synthesis: High-Fidelity DX7 Emulation](https://cycfi.github.io/q/q/v1.5/reference/synth/fm.html#_a_clean_room_dx7)
* [Granular Synthesis](https://cycfi.github.io/q/q/v1.5/reference/synth/grain.html#_overview)
* [Delay Lines and Fractional Ring Buffers with Interpolation](https://cycfi.github.io/q/q/v1.5/reference/misc/delay.html#_overview)
* [Envelope Followers: Peak, RMS, True RMS](https://cycfi.github.io/q/q/v1.5/reference/envelope.html)
* [Dynamics: Compressor, Expander, AGC](https://cycfi.github.io/q/q/v1.5/reference/dynamic.html#_overview)
* [Generators: Envelopes, LFOs, Windows, Noise](https://cycfi.github.io/q/q/v1.5/reference/synth.html#_generator)
* [Fast Math: Exp, Log, Pow and Decibel Approximations](https://cycfi.github.io/q/q/v1.5/reference/support/fast_math.html#_overview)

**Plugins and I/O**

* [CLAP-First Plugins, Wrapped by clap-wrapper for VST3, AudioUnit and Standalone](https://cycfi.github.io/q/q/v1.5/q_plug/architecture.html#_one_implementation_three_formats)
* [GUI with the Modern Elements C++ GUI Library](https://cycfi.github.io/q/q/v1.5/q_plug/reference/presenter.html#_overview)
* [Parameters, Presets, Saved State and HiDPI Zoom, Built In](https://cycfi.github.io/q/q/v1.5/q_plug/reference/controller.html#_overview)
* [Cross-Platform Audio and MIDI I/O, With Audio and MIDI Files](https://cycfi.github.io/q/q/v1.5/reference/q_io.html#_overview)

**Learning**

* [19 Step-by-Step Tutorials: From a Sine Wave to a DX7 Synth](https://cycfi.github.io/q/q/v1.5/tutorials.html#_overview)

## Three Layers

Q comes in three layers. The core stands on its own; the other two are optional and each builds on it.

<p align="center">
<img src="docs/modules/ROOT/images/q-layers.svg" width="680">
</p>

**Q, the core (`q_lib`):** The DSP library proper: filters, envelopes and dynamics, oscillators and synthesis, pitch detection, MIDI 1.0 and 2.0, and the support facilities they share. It is header-only and needs only the C++ standard library and the header-only Cycfi infra, so it runs on small microcontrollers as readily as on a desktop. See the [Q Reference](https://cycfi.github.io/q/q/v1.5/reference/q_lib.html).

**QIO (`q_io`):** Audio and MIDI input and output for a desktop application: devices, streams and audio files, built on RtAudio and libremidi. The tests and examples use it; an application with its own I/O, a plugin for one, does without it. See the [QIO Reference](https://cycfi.github.io/q/q/v1.5/reference/q_io.html).

**QPlug (`q_plug`):** A framework for building audio plugins: write the DSP, the parameters and an Elements GUI as three plain classes, and get CLAP, VST3 and AudioUnit plugins and a standalone app. It is off by default. See the [QPlug Reference](https://cycfi.github.io/q/q/v1.5/q_plug/index.html).

## Dependencies

None is installed by hand: CMake brings each in, pinned, the first time you configure.

**Q, the core (`q_lib`):** Only the C++ standard library and the header-only [Cycfi infra](https://github.com/cycfi/infra), a git submodule. A clone without the submodule still builds: CMake fetches infra instead.

**QIO (`q_io`):** [RtAudio](https://github.com/thestk/rtaudio) for audio and [libremidi](https://github.com/celtera/libremidi) for MIDI 1.0 and 2.0, libremidi from a Cycfi fork that carries bug fixes sent upstream.

**QPlug (`q_plug`):** [Elements](https://github.com/cycfi/elements) for the GUI, [CLAP](https://github.com/cycfi/clap) and [clap-wrapper](https://github.com/free-audio/clap-wrapper) for the plugin formats and the standalone app, and [nlohmann json](https://github.com/nlohmann/json) for state and presets. Fetched only when QPlug is built.

The compiler, CMake and the few system packages each platform needs are in [Q Setup and Installation](https://cycfi.github.io/q/q/v1.5/setup.html#_dependencies) and [QPlug Setup and Installation](https://cycfi.github.io/q/q/v1.5/q_plug/setup.html#_dependencies).

## Where to Start

The documentation follows the path through Q:

1. **Set up.** [Q Setup and Installation](https://cycfi.github.io/q/q/v1.5/setup.html) builds Q and QIO with their tests and examples; [QPlug Setup and Installation](https://cycfi.github.io/q/q/v1.5/q_plug/setup.html) adds what plugins need.
2. **Learn by example.** The [Q Tutorials](https://cycfi.github.io/q/q/v1.5/tutorials/index.html) go from a sine oscillator to polyphonic synths, easiest first; the [QPlug Tutorials](https://cycfi.github.io/q/q/v1.5/q_plug/tutorials/index.html) build a plugin.
3. **Look things up.** The [Q Reference](https://cycfi.github.io/q/q/v1.5/reference/q_lib.html), which opens with [Fundamentals](https://cycfi.github.io/q/q/v1.5/fundamentals.html), the [QIO Reference](https://cycfi.github.io/q/q/v1.5/reference/q_io.html) and the [QPlug Reference](https://cycfi.github.io/q/q/v1.5/q_plug/index.html).

## PSOLA Pitch Shifting (`q/fx/psola.hpp`)

`cycfi::q::psola` is a sample-by-sample pitch shifter that chains the real
`bacf_period_detector` cycle detection into time-domain PSOLA grain synthesis
(`q/synth/grain.hpp`). The public header is
[`q_lib/include/q/fx/psola.hpp`](q_lib/include/q/fx/psola.hpp) and the
implementation is [`q_lib/src/psola.cpp`](q_lib/src/psola.cpp).

- **Cycle confirmation.** The detector is extended with
  `bacf_period_detector::accepted_cycle()`, which returns the final winning
  sub-collector candidate of the latest analysis: `valid`, the hysteresis-
  interpolated fractional edge positions `first`/`second` on the monotonic
  original sample axis (they survive half-window migration, ring eviction and
  internal silence resets), `period == (second - first) / harmonic`, the
  adopted `harmonic` divisor and `analysis_end` (cumulative samples received).
  `bacf_period_detector::reset()` keeps the configuration and clears all
  state and the absolute count.
- **Pitch shift without resampling.** Confirmed source periods manage a
  fixed-size PCM history ring. Existing `q::grain` particles read that
  history at rate 1 (a grain keeps a constant delay; the ring's write motion
  plays the source verbatim, so the resonance/envelope content is preserved).
  Grain spacing follows the independent target period
  `target_period = source_period / factor`, with `factor` in `[0.5, 2]`
  (`set_factor`, finite values only; invalid arguments throw
  `std::invalid_argument` before state changes). Overlapping grains are
  normalized by the sum of the *actual* Hann window weights at each sample,
  so variable overlap counts and changing periods are handled instead of
  assuming exactly two equal grains. Cycles with periodicity below 0.9,
  silence and aperiodic material use the same fixed-delay dry path; in-flight
  grains always finish safely. After construction, processing, `set_factor`
  and `reset` perform no heap allocation or release.
- **Fixed latency.** `latency()` returns
  `8 * ceil(sample_rate / min_hz)` (4800 for 48 kHz / 80 Hz). Every call
  consumes and returns one sample; the first `latency` outputs are exactly
  zero and the stream length is unchanged.

### Offline usage: pad, trim, keep the original length

Because the processor delays the signal by `latency` frames and fills the
front with zeros, an N-frame source track is used like this (the pattern
demonstrated by [`examples/psola.cpp`](examples/psola.cpp)):

1. Append `latency` zero frames to the N source frames (the tail padding
   lets the last grains finish).
2. Feed all `N + latency` frames through `psola` one sample at a time.
3. Discard the first `latency` output frames (the latency fill) and keep the
   next **N** frames — the result has the original track length.

```cpp
cycfi::q::psola psola(48000.0f, 80.0f, 1000.0f);
psola.set_factor(1.25f);                 // output fundamental = 1.25 * input
std::size_t const L = psola.latency(); // 4800

std::vector<float> in = source;        // N frames
in.insert(in.end(), L, 0.0f);          // 1) append latency zeros

std::vector<float> out(in.size());
for (std::size_t i = 0; i < in.size(); ++i)
   out[i] = psola(in[i]);              // 2) process N + L frames

std::vector<float> result(source.size());
for (std::size_t i = 0; i < source.size(); ++i)
   result[i] = out[L + i];             // 3) drop front L, take N frames
```

`psola_state state() const` reports the real production counters
(`input_frames`, `output_frames`, `accepted_cycles`, `spawned_grains`,
`active_grains`) and the finite source/target periods and current
`window_sum`; fields without a valid state are zero.

The task suite (`task_tests/psola.cpp`, groups `epochs` / `render` /
`lifetime`) and the example are built and run by:

```bash
bash task_support/run.sh target
```

## <a name="jdeguzman"></a>The Author

<img align="right" src="https://github.com/cycfi/elements/blob/assets/images/joel.jpg?raw=true" width="200">

Joel got into electronics and programming in the 80s because almost
everything in music, his first love, is becoming electronic and digital.
Since then, he builds his own guitars, effect boxes and synths. He enjoys
playing distortion-laden rock guitar, composes and produces his own music in
his home studio.

Joel de Guzman is the principal architect and engineer at [Cycfi
Research][1]. He is a software engineer specializing in advanced C++ and an
advocate of Open Source. He has authored a number of highly successful Open
Source projects such as [Boost.Spirit][3], [Boost.Phoenix][4] and
[Boost.Fusion][5]. These libraries are all part of the [Boost Libraries][6],
a well respected, peer-reviewed, Open Source, collaborative development
effort.

[1]: https://www.cycfi.com/
[2]: https://ciere.com/
[3]: http://tinyurl.com/ydhotlaf
[4]: http://tinyurl.com/y6vkeo5t
[5]: http://tinyurl.com/ybn5oq9v
[6]: http://tinyurl.com/jubgged

## Discord

Join the [Discord channel](https://discord.gg/4MymV4EaY5) to discuss Q and chat with the developer.

*Copyright (c) 2014-2026 Joel de Guzman. All rights reserved.*
*Distributed under the [MIT License](https://opensource.org/licenses/MIT)*
