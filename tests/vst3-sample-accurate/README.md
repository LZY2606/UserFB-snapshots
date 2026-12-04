# VST3 sample-accurate parameter automation test

This directory contains a self-contained test for the opt-in VST3 feature that applies
host parameter changes at sample position instead of once per block.

It uses only the project's own VST3 headers (`distrho/src/travesty`), the C++ standard
library and the real exported VST3 processor interface. No commercial host, audio device,
GUI or third-party library is required.

## How a plugin enables the option

Add one macro to the plugin's `DistrhoPluginInfo.h`:

```c
#define DISTRHO_PLUGIN_WANT_VST3_SAMPLE_ACCURATE_PARAMETER_CHANGES 1
```

That is the entire plugin-side change. The existing `Plugin::run(inputs, outputs, frames,
midiEvents, midiEventCount)` (or the no-MIDI overload) is called once per segment; no extra
processing function is needed. The macro defaults to `0`, so plugins that do not define it
keep the original block-based behaviour.

Build the plugin as a normal VST3 target (`vst3` in the Makefile or `TARGETS vst3` with
CMake). Enabling the macro has no effect on other plugin formats.

## Files

- `SampleAccurateTestPlugin.cpp` - a UI-less VST3 DSP plugin with two integer parameters
  (Gain and Mute). It only implements the ordinary `Plugin` API. Every `run()` call is
  recorded (segment length, MIDI input, time position, parameter state) and emits one MIDI
  CC output event so the test can observe segment boundaries.
- `SampleAccurateTestRecorder.h` - instrumentation shared between the plugin and the host.
- `FakeHostTest.cpp` - the fake VST3 host. It loads the plugin through `GetPluginFactory`
  and drives the real `v3_component` / `v3_audio_processor` interfaces, exactly as a host
  would. It never calls DPF's scheduling helper directly.
- `build-and-run.sh` - builds and runs the test.

## What is covered

- Nonzero input audio, two input parameter queues, MIDI events on parameter boundaries and
  plugin-emitted MIDI output.
- Expected audio computed independently from an explicit step-interval table, then compared
  against the processor output.
- The same absolute-time schedule fed as one large block and as several smaller host blocks;
  audio, events and segment split points must match.
- A point exactly at the end of the block (`offset == block length`): committed at the block
  tail, no zero-length `run()`.
- Duplicate points for one parameter at the same offset: the last point in the queue wins;
  different parameters at the same offset are applied in stable parameter-id order.
- A zero-frame block.
- Invalid queues (negative offset, offset past the block end, descending offsets) rejected
  before any audio is processed.
- Internal MIDI CC parameters routed into MIDI rather than applied as DSP parameters.
- In-place processing (output buffers alias input buffers).

## Build and run

From the DPF repository root:

```sh
tests/vst3-sample-accurate/build-and-run.sh
```

The run prints `VST3_SAMPLE_ACCURATE_OK` on success and exits non-zero on failure.
Build output goes to `$TMPDIR/dpf-vst3-sample-accurate`.
