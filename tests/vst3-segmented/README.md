# Sample-accurate VST3 parameter segmentation

This directory contains a self-contained, UI-less test for sample-accurate VST3 parameter handling.

## What is being tested

DPF VST3 historically applied frame-0 parameter changes before `run()` and every other queued change
only after the whole block had run, so a gain switch or gate scheduled inside a block was always one
block late.

When a plugin defines

```c
#define DISTRHO_PLUGIN_VST3_SAMPLE_ACCURATE_PARAMETERS 1
```

in its `DistrhoPluginInfo.h`, the VST3 layer instead merges the boundaries of every host parameter
queue and calls the plugin's existing `run()` once per sub-block at each boundary. The plugin does not
need a new processing function, and values stay discrete (staircase); there is no interpolation.

Semantics implemented and verified here:

- audio before each boundary is processed first, then the new values are applied at the boundary;
- several points for the same parameter at the same offset keep the last queued value;
- simultaneous changes to different parameters are applied in stable parameter-id order;
- offsets must be in `[0, block length]`; an update exactly at the block length is committed at the
  tail without producing a zero-length run;
- negative offsets, offsets past the block and out-of-order queues are rejected (`V3_INVALID_ARG`)
  before any audio of the block is processed;
- input MIDI events are assigned to the half-open interval they fall in and rebased to segment-local
  frames, while plugin MIDI output frames get the segment start added back (each event emitted once);
- internal MIDI-CC parameters keep using the existing MIDI mapping instead of becoming DSP parameters;
- `TimePosition` inside each segment is the original block context advanced by the frames already
  processed, while transport discontinuities are only reflected at the original block start;
- output parameters, trigger resets and host notifications are settled once for the whole block;
- in-place input/output buffers and inactive buses keep working.

Plugins that leave the macro unset (the default) keep the exact historical behaviour, which the
`off` build proves by never splitting a block and by tolerating a malformed queue.

## Layout

- `plugins/SegmentedTestPlugin.cpp` - the small DPF plugin (1 in / 1 out, MIDI in/out, TimePosition,
  a trigger, an output parameter and a state), built from one source into two variants;
- `plugins/on/DistrhoPluginInfo.h` - enables `DISTRHO_PLUGIN_VST3_SAMPLE_ACCURATE_PARAMETERS`;
- `plugins/off/DistrhoPluginInfo.h` - leaves it disabled;
- `host/vst3_fakes.hpp` - minimal C++ fakes of `IParameterChanges`, `IParamValueQueue`,
  `IEventList` and `IBStream`, built only on the travesty headers shipped inside DPF;
- `host/fake_host.cpp` - a fake host that `dlopen()`s a real VST3 plugin and drives it exclusively
  through the exported factory/component/audio-processor interfaces (it never calls a DPF helper).

The fake host independently computes the expected staircase output from an absolute-time schedule,
then replays the same schedule through several host block sizes (60, 16, 13 and 7 frames) and checks
that the resulting audio, run segmentation and MIDI events are identical regardless of block
boundaries. Tail points, same-offset duplicates, zero-frame blocks, invalid queues, in-place
processing, inactive buses, MIDI-CC routing and per-segment TimePosition are covered too.

## Build and run

No commercial host, sound card or GUI is required.

```sh
make test
```

This builds both VST3 plugin dylibs and the fake host and runs:

```
build/bin/fake_host build/bin/segmented_on.dylib on
build/bin/fake_host build/bin/segmented_off.dylib off
```

## How to enable it in your own plugin

Set the following in the plugin's `DistrhoPluginInfo.h` (VST3 builds only; the macro defaults to 0):

```c
#define DISTRHO_PLUGIN_VST3_SAMPLE_ACCURATE_PARAMETERS 1
```

No changes to `run()` are needed: the framework partitions the block and invokes the same `run()`
for every sub-block.
