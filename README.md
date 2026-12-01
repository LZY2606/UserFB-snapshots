
libde265 - open h.265 codec implementation
==========================================

![libde265](libde265.png)

libde265 is an open source implementation of the h.265 video codec.
It is written from scratch and has a plain C API to enable
a simple integration into other software.

libde265 supports WPP and tile-based multithreading and includes SSE, AVX2 and AVX-512
optimizations.
The decoder includes all features of the Main profile, and it supports Main 10 and the
Range Extensions: bit depths from 8 to 16 bit (independently for luma and chroma), the
4:2:0, 4:2:2, 4:4:4 and monochrome chroma formats, and the Range Extensions coding tools.
It correctly decodes almost all conformance streams (see
[[wiki page](https://github.com/strukturag/libde265/wiki/Decoder-conformance)]).

A list of supported features are available in the [wiki](https://github.com/strukturag/libde265/wiki/Supported-decoding-features).

For latest news check our website at http://www.libde265.org

The library comes with two example programs:

- dec265, a simple player for raw h.265 bitstreams.
          It serves nicely as an example program how to use libde265.

- sherlock265, a Qt-based video player with the additional capability
          to overlay some graphical representations of the h.265
          bitstream (like CU-trees, intra-prediction modes).

Example bitstreams can be found, e.g., at this site:
  ftp://ftp.kw.bbc.co.uk/hevc/hm-10.1-anchors/bitstreams/ra_main/

Approximate performance for WPP, non-tiles streams (measured using the `timehevc`
tool from [the GStreamer plugin](https://github.com/strukturag/gstreamer-libde265)).
The tool plays a Matroska movie to the GStreamer fakesink and measures
the average framerate.

| Resolution        | avg. fps | CPU usage |
| ----------------- | -------- | --------- |
| [720p][1]         |  284 fps |      39 % |
| [1080p][2]        |  150 fps |      45 % |
| [4K][3]           |   36 fps |      56 % |

Environment:
- Intel(R) Core(TM) i7-2700K CPU @ 3.50GHz (4 physical CPU cores)
- Ubuntu 12.04, 64bit
- GStreamer 0.10.36

[1]: http://trailers.divx.com/hevc/TearsOfSteel_720p_24fps_27qp_831kbps_720p_GPSNR_41.65_HM11_2aud_7subs.mkv
[2]: http://trailers.divx.com/hevc/TearsOfSteel_1080p_24fps_27qp_1474kbps_GPSNR_42.29_HM11_2aud_7subs.mkv
[3]: http://trailers.divx.com/hevc/TearsOfSteel_4K_24fps_9500kbps_2aud_9subs.mkv


Building
========

[![Build Status](https://github.com/strukturag/libde265/workflows/build/badge.svg)](https://github.com/strukturag/libde265/actions) [![Build Status](https://ci.appveyor.com/api/projects/status/github/strukturag/libde265?svg=true)](https://ci.appveyor.com/project/strukturag/libde265)

libde265 uses the CMake build system.
To compile libde265, run
````
mkdir build
cd build
cmake ..
make
````

libde265 has no dependencies on other libraries, but both optional example programs
have dependencies on:

- SDL2 (optional for dec265's YUV overlay output),

- Qt (required for sherlock265),

- libswscale (required for sherlock265 if libvideogfx is not available).

- libvideogfx (required for sherlock265 if libswscale is not available,
  optional for dec265).

Libvideogfx can be obtained from
  http://www.dirk-farin.net/software/libvideogfx/index.html
or
  http://github.com/farindk/libvideogfx


Build using cmake
=================

cmake scripts to build libde265 and the sample scripts `dec265` and `enc265` are
included and can be compiled using these commands:

```
mkdir build
cd build
cmake ..
make
```

You can disable building of the example programs by running `cmake` with
<pre>
  -DENABLE_DECODER=off     Do not build the dec265 decoder program.
  -DENABLE_SHERLOCK265=off Do not build the sherlock265 visual inspection program.
</pre>

Optimized (non-Debug) builds hide all symbols except the public API, which makes
the decoder faster and the shared library smaller. The encoder and the internal
development tools need the internal symbols, so enabling them keeps everything
exported. To export all symbols even from an optimized decoder-only build, run
`cmake` with
<pre>
  -DFORCE_FULL_VISIBILITY=on
</pre>

Additional logging information can be turned on and off using these `./configure` flags:
<pre>
  -DDE265_LOG_LEVEL={error;info;debug;trace}
</pre>


Picture-level parallelism
==========================

Besides the existing within-picture parallelism (WPP rows, tiles and parallel
deblocking/SAO on the worker thread pool), libde265 can schedule two pictures
at once when their reference dependencies allow it.

The switch is part of the public C API:

```c
de265_error de265_set_picture_parallelism(de265_decoder_context* ctx, int mode);
int         de265_get_picture_parallelism(de265_decoder_context* ctx);
```

- `mode = 1` (the default) selects the original path: NAL parsing and picture
  decoding are driven one picture at a time by the calling thread; the worker
  threads only parallelize the work inside a single picture.
- `mode = 2` enables dual-picture scheduling (`libde265/picture-scheduler.cc`).
  NAL headers, POC, RPS and reference lists are still parsed in input order on
  the calling thread. A picture's slice/CABAC/CTB tasks are submitted to the
  **existing** worker pool only after every picture in its reference lists has
  completed reconstruction, deblocking and SAO (a conservative whole-picture
  dependency granularity; no cross-picture CTB pipeline). At most two pictures
  have compute tasks in flight at the same time, and no additional thread pool
  is created. Pictures may finish out of order, but they are handed to the
  original DPB/reorder/output logic strictly in decoding order, so display
  order, the three planes, PTS, `user_data` and the image release rules are
  identical to mode 1.

Mode 2 is enabled for the supported milestone: fixed parameter sets and
picture size, a single layer, progressive 8-bit 4:2:0 Main-profile streams
with the default image allocator and at least one worker thread
(`de265_start_worker_threads()` with a positive count). With zero worker
threads both modes use the sequential path, and any stream outside the
envelope (other chroma formats/bit depths, parameter-set or size changes, ...)
transparently keeps the mode-1 behaviour and output.

Return values and configuration lifetime:

- Values other than `1` and `2` return `DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE`
  and leave the current value unchanged.
- The mode is stream-generation configuration. It can only be changed before
  the first input has been pushed or after `de265_reset()`, and only while the
  pending input queue and all in-flight picture work are empty. Otherwise the
  call returns the new `DE265_ERROR_PICTURE_PARALLELISM_BUSY` error code
  (22) and the value is unchanged.
- `de265_reset()` preserves the configured mode, stops/joins the worker pool,
  clears the old stream's tasks, notifications and output queues and restarts
  the pool with the previous worker count, so the instance can be reused for a
  new stream. `de265_free_decoder()` performs the same quiesce/join before
  destruction.

Calling-thread constraints: the existing single-owner-thread rule still
applies — all `de265_*` calls on one context (push, decode, query, retrieve
and release pictures, reset, free and the mode getter/setter) must be
serialized by the caller. The internal pool threads are managed by
libde265; applications that decode multiple streams should use one context
(and one owner thread) per stream, as before. The scheduler's test
observation seams (`de265_psched::TestControl` in
`libde265/picture-scheduler.h`) are inert unless the test suite arms a
bounded condition-variable barrier; they are used by `tests/picture_parallel.cc`
to pin the scheduling order without sleeps or timing-based judgments.

In-flight hold relationships: while a picture job is computing, the scheduler
holds a lifetime reference on its own `de265_image` and on every image in
its slice reference lists (`de265_image::scheduler_hold_count`). The DPB slot
reuse path never recycles (releases, reallocates or deletes) a held image,
even if a later RPS has already revoked an older reference's qualification.
The hold is released only after the job's reconstruction and post-processing
have finished. Together with the two-picture compute cap and the parameter-set
DPB capacity this bounds the extra picture/task state: the scheduler is not a
second unbounded DPB and cannot accumulate a whole decoded video when the
application stops consuming output. Output back-pressure
(`DE265_ERROR_IMAGE_BUFFER_FULL`), flush, reset and free all drain or tear
down this state and can be recovered without losing or duplicating frames.

The command-line example `examples/picture_parallel_demo.cc <file>` decodes
the same clip with modes 1 and 2 and compares the full per-frame pixel
summaries and PTS sequences; it exits 0 only when they agree. The task
harness `bash task_support/run.sh target` force-builds the new production
header/source and the public-API consumer, then runs the demo,
`tests/picture_parallel.cc` (registered as the `dependency`, `lifetime` and
`compat` task groups) and the normal decoding baseline.


Building using vcpkg
====================

You can build and install libde265 using the [vcpkg](https://github.com/Microsoft/vcpkg/) dependency manager:

```
git clone https://github.com/Microsoft/vcpkg.git
cd vcpkg
./bootstrap-vcpkg.sh
./vcpkg integrate install
./vcpkg install libde265
```

The libde265 port in vcpkg is kept up to date by Microsoft team members and community contributors. If the version is out of date, please [create an issue or pull request](https://github.com/Microsoft/vcpkg) on the vcpkg repository.


Prebuilt binaries
=================

Binary packages can be obtained from this [launchpad site](https://launchpad.net/~strukturag/+archive/libde265).


Software using libde265
=======================

Libde265 has been integrated into these applications:

- libheif [source](https://github.com/strukturag/libheif)

- gstreamer plugin, [source](https://github.com/strukturag/gstreamer-libde265), [binary packages](https://launchpad.net/~strukturag/+archive/libde265).

- VLC plugin [source](https://github.com/strukturag/vlc-libde265), [binary packages](https://launchpad.net/~strukturag/+archive/libde265).

- Windows DirectShow filters, https://github.com/strukturag/LAVFilters/releases

- ffmpeg fork, https://github.com/farindk/ffmpeg

- ffmpeg decoder [source](https://github.com/strukturag/libde265-ffmpeg)

- libde265.js JavaScript decoder [source](https://github.com/strukturag/libde265.js), [demo](https://strukturag.github.io/libde265.js/).


## Packaging status

[![libde265 packaging status](https://repology.org/badge/vertical-allrepos/libde265.svg?exclude_unsupported=1&columns=3&exclude_sources=modules,site&header=libde265%20packaging%20status)](https://repology.org/project/libde265/versions)


License
=======

The library `libde265` is distributed under the terms of the GNU Lesser
General Public License. The sample applications are distributed under
the terms of the MIT license.

See `COPYING` for more details.

The short video clip in the 'testdata' directory is from the movie 'Girl Shy', which is in the public domain.

Copyright (c) 2013-2014 Struktur AG<br>
Copyright (c) 2013-2026 Dirk Farin<br>
Contact: Dirk Farin <dirk.farin@gmail.com>
