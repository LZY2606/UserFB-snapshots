# OPL3 four-operator quantisation reference

This document describes the independent reference model added for the DOSBox
OPL3 synthesis path in libADLMIDI, what it covers, and what it deliberately
does not.

## Purpose

The goal is a regression harness for the four-operator OPL3 connection
algorithms that is derived from the register sequence and the mathematical
definition of the synthesis, not from recorded production PCM. The harness
compares:

* the internal `DBOPL::Chip` (`WriteReg` / `GenerateBlock3`) used by the
  library, and
* the public native-rate path (`adl_setRunAtPcmRate` + `adl_rt_rawOPL3` +
  `adl_generate`),

against a model that is written from scratch and does not include or link any
production source.

## Files

* `tests/opl_reference.hpp`, `tests/opl_reference.cpp` - the independent state
  model. It owns the state of the four operators (phase accumulator, envelope
  volume, state, 24-bit rate remainder, total level) and the two-slot feedback
  history. Its interface is plain C++ integers and does not reference any
  production type.
* `tests/opl_contract.cpp` - the test cases, registered through
  `task_support/check.h` as the `operators`, `topology` and `render` groups.
* `examples/opl_quantization.cpp` - renders a non-silent OPL tone through the
  public raw-OPL API and writes little-endian stereo float32 PCM.
* `doc/opl-quantization.md` - this document.

## Independent derivation

The reference rebuilds, from their definitions rather than from production
data:

* the half-step sine table, `sin((i + 0.5) * pi / 512) * 4084`, with its negated
  mirror;
* the exponential amplitude/quantisation table,
  `round(2^(-1 + (255 - 8i)/256) * 65536)`;
* the frequency multipliers for the 16 MULT values;
* the logarithmic decay/release increments and the fitted attack increments,
  including the iterative attack-rate search;
* the phase accumulator (`waveAdd = (fnum << block) * freqMul`, advanced by
  `WAVE_SH` bits per frame) and the 24-bit rate remainder (`rateIndex`, of which
  `RATE_SH` bits are consumed per forward step).

None of these values are read from the production `WaveTable`, `MulTable` or
rate caches, and the model never calls `GetSample`, `ForwardVolume`,
`ForwardWave` or any other production sample routine to produce an expectation.

## Covered scope

* Sine waveform only (waveform-select value 0).
* No LFO: tremolo and vibrato stay disabled, so `currentLevel == totalLevel`
  and `waveCurrent == waveAdd` at every block boundary.
* No rhythm mode.
* Key-scale-level attenuation: the fixtures keep the KSL bits of register 0x40
  clear. The reference implements the KSL shift as a no-op in that case; it is
  not exercised with non-zero KSL.
* One chip at the 49716 Hz native rate.
* All four 4-op connection algorithms (FMFM, AMFM, FMAM, AMAM) selected by the
  two C0 connection bits, over runs of at least 4096 frames.
* The plain two-operator FM and AM modes for the post-split control.
* Sustained envelopes (sustain bit set) and natural decay-to-silence (sustain
  bit clear).
* Immediate attack via an effective rate of at least 62, and decay/release
  rates that leave a non-zero 24-bit remainder.

## NOT covered

* LFO (tremolo, vibrato) and the global LFO phase.
* Rhythm / percussion mode and the percussion channel mapping.
* Non-zero key-scale-level and key-scale-rate settings.
* Waveforms other than the sine (the half-sine, absolute-sine, pulse and
  exponential waveforms).
* Other chips, other emulators, other sample rates, and the resampling and
  sequencer paths.
* The MIDI voice allocator; the public-path tests drive the chip purely through
  raw register writes and reserve nothing.

## Feedback timing

The per-frame ordering the model reproduces is:

```
mod     = (uint32)(old[0] + old[1]) >> feedback
old[0]  = old[1]
old[1]  = op0.GetSample(mod)      // this frame's op0 result
am      = old[0]                   // op0's previous result
```

The AM term and the first modulation input therefore always use the *older*
stored sample; this frame's op0 output only participates on the next frame.
Integer envelope control (attack/decay/release and the rate remainder) and
total-level attenuation are applied inside each operator before its waveform is
looked up, so they modulate the signal rather than acting as a final gain.

## Public-path comparison

The public render cases use `adl_setRunAtPcmRate(device, 1)` and configure the
chip with `adl_rt_rawOPL3` before generating. The model's signed 32-bit result
is compared sample for sample against the delivered 16-bit output after the
documented `[... , -32768, 32767]` clamp. Dynamic register writes are placed on
512-frame boundaries, matching `adl_generate`'s internal 512-frame buffer
boundary so an already-prefetched block is not reinterpreted.

Supplementary render cases check two independent instances, reset followed by
re-applying the same stream, and odd read sizes (1 / 7 / 127 frames) at the same
register event positions.

## Quantisation example

`examples/opl_quantization.cpp` renders 512 frames (at least the required 256)
of a non-silent four-operator FMFM tone and writes raw little-endian stereo
float32 PCM:

```
float32(L) float32(R) float32(L) float32(R) ...
```

Each value is `int16_sample / 32768`. The entry point removes any stale output
first, then writes the fresh file, and exits non-zero on any failure.

```
cmake ... (static build with the DOSBox emulator)
c++ -std=c++17 -I. -Iinclude examples/opl_quantization.cpp build/libADLMIDI.a -o opl_quantization
./opl_quantization out.f32
```
