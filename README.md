# hmp3 - Helix MP3 Encoder, with some additions

This repository contains a version of the Helix MP3 Encoder with some maintenance work applied to build on modern systems. This targets mostly Linux-based machines (tested on x86-64 and ARM), but project files for Visual Studio 2015 are also included.

## On the license of the Helix MP3 Encoder

This repository contains a source code copy of the Helix MP3 Encoder in the directory [./hmp3](./hmp3). Please study [./hmp3/LICENSE.txt](./hmp3/LICENSE.txt) for licensing information.

## On the license of other files in this repository

Files in this repository outside of the [./hmp3](./hmp3) directory are licensed under the terms of the MIT License, unless noted otherwise.

## Compiling

A Makefile tested on Linux is provided in this directory. With the usual build systems installed, a simple `make` should create a `hmp3` program binary in `builds/release`, along with compiled object files.

A binary with debug symbols can be generated with `make debug`.

## MPEG-1 mixed blocks

A mixed block is an MPEG-1 Layer III window-switching granule
(`window_switching_flag=1`, `block_type=2`) in which the two lowest
polyphase subbands keep the normal type-0 long window while every higher
subband uses the three short windows. It preserves low-frequency
resolution during a transient without discarding the long-window
representation of the bass content.

### Enabling mixed blocks

Mixed blocks are disabled by default and the default code path and
bitstream are unchanged. Opt in through the new public method on
`CMp3Enc`, which must be called **before** `L3_audio_encode_init`:

```cpp
CMp3Enc encoder;
encoder.set_mixed_blocks(1);          // enable; 0 disables again
```

The method returns `1` for the arguments `0` and `1`. Any other value
returns `0` and leaves the setting unchanged. Once an encoder has been
initialized successfully the setter is rejected (returns `0`), so mixed
mode is fixed for the lifetime of that encoder.

### Supported configuration

Mixed blocks are only enabled inside a narrow, fully tested range. If
mixed mode is requested outside it, `L3_audio_encode_init` fails and
returns zero, before any frame is produced:

* MPEG-1, Layer III
* 44.1 kHz sample rate
* two channel plain stereo (`mode == 0`), no MS/intensity joint stereo
* CBR at 64 kbps per channel (128 kbps total), no VBR
* generic CPU path (`cpu_select == 0`)
* no input resampling

Inside that range, every granule the existing transient detector
classifies as `block_type == 2` is emitted as a mixed block
(`mixed_block_flag=1`). Long (`block_type` 0/1/3) granules follow the
unchanged long window flow.

### Spectral layout

* The first 36 natural-frequency lines are the long region, covered by
  long scale factor bands 0..7, with no subblock gain.
* Short scale factor bands 3..11 cover the remaining lines, sent in
  scale-factor-band then window order, each window carrying its own
  subblock gain.
* Scale factor part 2 length follows the MPEG-1 mixed rule
  `17*slen1 + 18*slen2`, never scfsi.
* Big values are split into two implicit Huffman regions (the 36 long
  lines, then the short bands), followed by the count1 quad region;
  `big_values`, `count1`, signs and `part2_3_length` are all computed
  from the actually transmitted content.

A self-contained call sequence is in
[`examples/mixed_block_example.cpp`](examples/mixed_block_example.cpp).

### Command line

The reference CLI exposes the switch as `-MIXED0` / `-MIXED1`:

```
hmp3 input.wav output.mp3 -B64 -M0 -A44100 -U0 -SBT100 -MIXED1
```

An unsupported combination together with `-MIXED1` makes the CLI report
the failure before producing output instead of writing a partial file.

## Documentation

The encoder is documented over at the [HydrogenAudio Wiki page of the Helix MP3 encoder](https://wiki.hydrogenaud.io/index.php?title=Helix_MP3_Encoder).

## Use examples

* Create a ~128 kbps VBR MP3 file:
  
  `hmp3 input.wav output.mp3`

* Create a 128 kbps CBR MP3 file:
  
  `hmp3 input.wav output.mp3 -B64`

  (Note that `-B` denotes the bitrate **per channel**, thus stereo input files are being encoded with 128 kbps.)

* Create a ~185 kbps VBR MP3 file, encode frequencies above 16 kHz, with a highpass filter of 19 kHz applied:
  
  `hmp3 input.wav output.mp3 -V100 -HF2 -F19000`


