# h264bsd [![Build Status](https://github.com/oneam/h264bsd/actions/workflows/build.yml/badge.svg)](https://github.com/oneam/h264bsd/actions/workflows/build.yml)

This is a software-based library that was extracted from the Android project with the intention of being used elsewhere.

Some modifications have been made to the original project in order to remove the top-level API, add an alloc and free for encoder storage, convert to ARGB format, and add optimizations for certain platforms.

The intention is to provide a simple H.264 decoder that can be easily invoked from [ffi](http://en.wikipedia.org/wiki/Foreign_function_interface) systems.

## Implementation Notes

Currently, the process of decoding modifies the input data. This has tripped me a few times in the past so others should be aware of it.

The decoder only works nicely if it has a single consistent stream to deal with. If you want to change the width/height or restart the stream with a new access unit delimiter, it's better to shutdown and init a new decoder.

## Directories

* *src* The modified source.
* *test* Contains test data available for all platforms.
* *win* Visual Studio project files and test application.
* *posix* Simple c file that loads a test file and runs through a decode loop.
* *js* Pure JavaScript version of the library created using [emscripten](http://emscripten.org/ *Note: this version is largely deprecated and replaced with the wasm version.*
* *wasm* JavaScript WebAssembly version created using [emscripten](http://emscripten.org/).
* *ios* XCode project and objective-c wrapper classes.

This project was heavily inspired by [Broadway.js](https://github.com/mbebenita/Broadway). Much love to them for pioneering the idea.

## Building

This project generally uses [rake](https://github.com/ruby/rake) as a build tool, since I find it simple, clear, and compatible with many different environments.

On Windows, you can download rake along with Ruby using [RubyInstaller](https://rubyinstaller.org)
On Mac, ruby and rake are already installed

In most cases, once you've installed the dependencies, you can build by changing to the desired directory and running:

```
rake
```

Here are very basic instructions for building each version:

### wasm and js

wasm and js use emscripten and Terser.

* Instructions for getting started with emscripten are here: https://emscripten.org/docs/getting_started/index.html
* Terser is available here: https://www.npmjs.com/package/terser (You can override Terser for another compatible uglify tool using the `UGLIFY_JS` environment variable)

### Windows

A Visual Studio project is available for the library as well as a simple test application to ensure it works.

I don't have plans to create a VSCode version of the project any time soon.

### iOS

You should only need Xcode in order to build and test the iOS version of the library. A project file for the library and a simple wrapper application is provided.

### posix

The posix build has been tested with both gcc and clang and the test application only uses POSIX.2 system calls.

### test

The test files are generated from a snippet of the movie ["Big Buck Bunny"](https://peach.blender.org) with uncompressed frames provided by [Xiph.org](https://media.xiph.org)

The encoding is done using [FFMPEG](https://ffmpeg.org)

---

## SP switching-picture support (H.264 Extended profile)

This tree adds native C decoding of H.264 **SP (switching P) slices** to the
h264bsd path, covering the task's SP switch work.

### Supported scope

* Slice types `3` (SP) and `8` (SP + 5, "all slices of the picture are SP");
  `sp_for_switch_flag` and `slice_qs_delta` are parsed per slice and drive the
  clause 8.6 reconstruction. Slice header state is reset for every slice, so
  the switching flag/Qs can never leak across slices.
* `Qs = 26 + pic_init_qs_minus26 + slice_qs_delta`, validated to `[0,51]`;
  chroma Qs goes through the standard `QpC` mapping together with
  `chroma_qp_index_offset`. The normal slice/macroblock **QP** (driven by
  `slice_qp_delta` / `mb_qp_delta`) and **Qs** are kept strictly separate:
  QP drives the primary-branch residual scaling and all deblock thresholds,
  Qs drives the SP transform/switching-quantization synthesis.
* Both clause 8.6 branches are implemented in `src/h264bsd_sp.c`:
  `sp_for_switch_flag == 1` (secondary/switching SP, prediction transform
  quantized with Qs and added to the coded levels in the Qs domain) and
  `== 0` (primary/normal SP, QP-scaled residual added to the forward
  transformed prediction and re-quantized with Qs), with the specified
  rounding, shifts and `[0,255]` clipping at every stage. Luma 4x4 and
  chroma DC (2x2 Hadamard) / chroma AC are handled.
* Every SP inter macroblock form is routed through the existing motion
  compensation: P-skip, P_L0_16x16, 16x8, 8x16 and P_8x8 with all
  sub-partitions (8x8/8x4/4x8/4x4), including fractional motion. Legal intra
  macroblocks inside an SP slice (I_4x4 / I_16x16) and I_PCM keep using the
  existing intra/PCM paths.
* Reconstructed SP pictures are written into the DPB and marked as short-term
  references (NAL `nal_ref_idc != 0`), so subsequent P slices reference the
  SP reconstruction; nothing is patched only at picture output.
* Deblocking uses the normal QP (never Qs). For progressive SP macroblocks
  the task's boundary-strength rule is applied: macroblock-grid outer edges
  `bS=4` and internal 4x4 edges `bS=3`; the per-slice
  `disable_deblocking_filter_idc` / slice-boundary filtering rules still
  gate which edges are filtered. The legacy I/P strength derivation is
  unchanged for non-SP pictures.
* Single slice group, progressive (frame) coding, 8-bit 4:2:0, CAVLC, 4x4
  transform, POC type 0 and 2, and short-term references with reference-list
  reordering are covered.

Explicitly **not** supported and rejected with a decoder error instead of
masked output: SI slices (4/9), B slices (1/6), field coding, CABAC
(`entropy_coding_mode_flag=1` is rejected by the PPS parser), weighted
prediction (`weighted_pred_flag=1` is rejected by the PPS parser), custom
scaling matrices and the High-profile 8x8 transform.

### Regression tests

`tests/sp_switch_cases.c` is a self-contained C regression (it includes
`task_support/check.h` and defines `task_cases` / `task_case_count`; it has
no `main` — `task_support/driver.c` provides it). Small Annex-B streams are
built with an in-file C bit writer and CAVLC encoder; expected pixels come
from an independent integer model of clause 8.6, the MC filters and the
deblock process (production transform functions are never used to build
expectations). The three registered groups are `syntax`, `switching` and
`reference`, each with multiple content-asserting cases covering header
wiring, both SP branches, the primary/secondary sample-converging pair over
different references, successor P reference use (including a reorder P that
must select the old reference), all partitions/sub-partitions, skip,
intra/I_PCM, fractional motion, QP!=Qs across a /6 boundary, distinct Cb/Cr,
multi-slice state reset with deblocking enabled, multi-reference reorder,
two interleaved decoder instances, and the original Baseline I/P starter
streams.

```sh
bash task_support/run.sh baseline   # original I/P production path
bash task_support/run.sh target     # rebuilds src/*.c, runs the SP tests,
                                    # the fixed SP probe, examples and baseline
```

### Example decoder

`examples/sp_decode.c` accepts an input Annex-B stream and a raw output YUV
path, decodes the whole segment including the flush tail through the public
`h264bsd` API, and writes tightly packed planar YUV 4:2:0 (Y, then Cb, then
Cr, no padding); every output picture is concatenated in output order. It
returns non-zero on read/write/decode failure or empty output.

```sh
cc -std=c99 -O1 -Isrc -I. src/*.c examples/sp_decode.c -o sp_decode
./sp_decode input.264 output.yuv
```

`task_support/run.sh target` builds and runs this example on the fixed
zero-sample SP probe and verifies the resulting 768-byte (16x16 4:2:0 x2)
all-zero YUV with `task_support/check_yuv`.
