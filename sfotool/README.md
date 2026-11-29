# SFOTool for TinySoundFont
A tool to create heavily compressed .SFO files from .SF2 SoundFont files.

## Purpose
SFO files are just regular SoundFont v2 files with the entire block of raw PCM samples replaced
with a single Ogg Vorbis compressed stream. Unlike .sf3 files, which can have every separate font
sample compressed individually, this will compress the entire sound data as if it were a single
sample. This results in much higher compression than processing samples individually but also
higher loss of quality.

## Usage Help
```sh
sfotool <SF2/SFO>: Show type of sample stream contained (PCM or OGG)
sfotool <SF2> <WAV>: Dump PCM sample stream to .WAV file
sfotool <SFO> <OGG>: Dump OGG sample stream to .OGG file
sfotool <SF2/SFO> <WAV> <SF2>: Write new .SF2 soundfont file using PCM sample stream from .WAV file
sfotool <SF2/SFO> <OGG> <SFO>: Write new .SFO soundfont file using OGG sample stream from .OGG file
sfotool --subset <SF2> <SF2> <bank:preset[,bank:preset...]>: Write a new .SF2 with only the given presets and their samples
```

## Extracting a subset of presets

`--subset` writes a new SoundFont that keeps only the presets named by
`bank:preset` pairs. Bank and preset numbers are never renumbered; the output
keeps them exactly as they were in the input, and the surviving records are
written in the original `phdr` order.

```sh
sfotool --subset full.sf2 small.sf2 0:0,0:12,128:3
```

How records are selected:

- The walk starts from the original hydra records, not from the flattened playback
  regions a synthesizer would build. Every global and local zone of a selected
  preset is kept.
- Instruments and samples are retained by following the `instrument` (41) and
  `sampleID` (53) generator references from those zones. Anything unreachable is
  dropped.
- If a kept sample is one half of a stereo pair (it has a `sampleLink`), the
  other half is kept as well and the `sampleLink` value is remapped.
- `phdr`/`pbag`/`pgen`/`pmod`, `inst`/`ibag`/`igen`/`imod` and `shdr` are
  re-closed: record order matches the input, bag boundaries and terminating
  records are rebuilt, and referenced IDs are updated. All other generator and
  modulator bytes are copied unchanged.
- The sample pool is repacked. Each kept sample contributes its original
  `[start,end)` window plus the 46 guard samples that follow it. Overlapping or
  adjacent source ranges are merged and copied once, in source order, so a
  shared PCM region is never duplicated. `start`, `end`, `startLoop` and
  `endLoop` are shifted by the same amount, which keeps sample rate, pitch,
  loop and address-generator semantics intact (a `0:0` loop pair, meaning the
  sample does not loop, is kept at zero). The output ends with an `EOS`
  record pointing at the new end of the pool, and RIFF/LIST sizes and odd-size
  padding are recomputed.
- `INFO` and other unknown chunks that are neither hydra nor `smpl` are copied
  byte for byte, including their payload and padding.

Only ordinary 16-bit PCM `.sf2` files are accepted. `sm24`, `smpo` and ROM
samples are rejected. Rejected input (empty or malformed preset list, missing
preset, invalid references, unsorted bag indices, bad sample links, samples
reaching past `smpl`) leaves an existing output file untouched. The subset
writer uses only the C standard library and no audio device or codec.


## Making a .SFO file from a .SF2 file
1. Dump the PCM data of a .SF2 file to a .WAV file  
   `sfotool <SF2> <WAV>`
2. Compress the .WAV file to .OGG (i.e. with [Audacity](https://www.audacityteam.org/download/legacy-windows/))  
   Make sure to choose the desired compression quality level
3. Build the .SFO file from the .SF2 file and the new .OGG  
   `sfotool <SF2> <OGG> <SFO>`

# License
SFOTool is available under the [Unlicense](http://unlicense.org/) (public domain).
