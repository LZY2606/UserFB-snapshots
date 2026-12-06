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

## H.264 SP switching slices (Extended profile)

This tree adds native C support for H.264 **SP (switching primary)** slices
(slice_type `3` and `8`) to the h264bsd decoder path, including the clause
8.6 switching reconstruction used to make two bitstreams with different
reference pictures converge on sample-identical switch pictures and then
continue with ordinary P frames.

Supported scope:

- progressive (frame) 8-bit 4:2:0, Extended profile (`profile_idc` 88) and
  the existing Baseline (`66`) I/P path;
- CAVLC, 4x4 transform, a single slice group, POC type 0 and 2, short-term
  reference pictures and reference-picture-list reordering;
- `sp_for_switch_flag` and `slice_qs_delta` wired into the reconstruction:
  `QsY = Clip3(0,51, pic_init_qs_minus26 + slice_qs_delta)` with the H.264
  chroma QP mapping (including `chroma_qp_index_offset`); the normal QP
  (`pic_init_qp_minus26`/`slice_qp_delta`/`mb_qp_delta`) is kept separate
  and still drives the deblocking thresholds;
- SP inter macroblocks: P_Skip and 16x16 / 16x8 / 8x16 plus all P_8x8
  sub-partitions (8x8, 8x4, 4x8, 4x4) with the existing quarter-pel luma
  and eighth-pel chroma motion compensation;
- legal intra macroblocks (I_4x4, I_16x16) and I_PCM inside SP slices keep
  the normal reconstruction; decoded SP pictures are stored in the DPB and
  can be referenced by later P/SP pictures;
- deblocking follows the normal QP and the per-slice
  `disable_deblocking_filter_idc` / alpha / beta and slice-boundary rules;
- unsupported combinations (SI slices types 4/9, B slices, field/MB-affine
  coding, CABAC, weighted prediction, custom scaling matrices, 8x8
  transform, 4:2:2/4:4:4) are rejected with a decoder error instead of being
  masked into a successful picture.

The regression suite is `tests/sp_switch_cases.c` (registered through
`task_support/check.h` and `task_support/driver.c`; it defines no `main`).
It generates small Annex-B streams with a C bit writer and a compact CAVLC
encoder, checks syntax/state, the clause 8.6 reconstruction against an
independent integer model of the three YUV planes, the
primary/secondary sample convergence, DPB reference continuation, and
skip/intra/I_PCM/multi-slice/multi-reference/two-instance cases, plus the
original Baseline I/P contract. Run everything with:

```
bash task_support/run.sh baseline   # original I/P production path
bash task_support/run.sh target     # rebuild src, run the new suites,
                                    # the fixed SP probe, the example and baseline
```

A standalone command-line decoder example is provided at
`examples/sp_decode.c`:

```
cc -std=c99 -O1 -Isrc -I. src/*.c examples/sp_decode.c -o sp_decode
./sp_decode input.264 output.yuv
```

It decodes the whole Annex-B segment and writes tightly packed planar
8-bit YUV 4:2:0 frames back-to-back (Y then Cb then Cr per frame, no
cropping). It exits non-zero on open/read/write/decode failure or when no
picture is produced. The implementation, tests and example use only the
bundled C sources; no external decoder or runtime download is required.
