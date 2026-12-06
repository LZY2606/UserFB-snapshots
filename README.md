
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


Picture-level parallelism (decoding two pictures at once)
==========================================================

Besides the existing intra-picture parallelism (WPP rows, tiles and parallel
deblock/SAO tasks inside one picture), the decoder can overlap the *computation
of two independent pictures* inside a single context.  This is opt-in and the
default behaviour is unchanged.

```c
de265_error de265_set_picture_parallelism(de265_decoder_context* ctx, int value);
int         de265_get_picture_parallelism(de265_decoder_context* ctx);
```

- `1` (default): the original strict decode-order path.  One picture is
  processed at a time and all existing WPP/tiles/filter threading is used
  exactly as before.
- `2`: picture-parallel mode.  NAL headers, POC computation, reference picture
  sets and reference lists are still parsed **in input order on the calling
  thread**.  A picture's compute task is submitted to the existing worker
  thread pool only after every picture it references has completed
  reconstruction, deblocking **and** SAO.  At most two pictures are computing
  at the same time; two pictures that do not depend on each other therefore
  run on separate worker threads and really overlap.  Each picture keeps its
  own slice units, CABAC/WPP context models, parameter-set references and
  resolved reference identity.  Pictures may finish out of order, but the
  scheduler retires them strictly in decode order and feeds the unchanged DPB
  reorder/output logic, so display order, the three planes, PTS, user data and
  image-release rules are identical to mode `1`.

Picture-parallel mode only takes effect when worker threads were started with
`de265_start_worker_threads(ctx, n)` with `n > 0`.  With zero worker threads
(or when the setting is `1`) the sequential path is used.

Changing the setting
-------------------

- Only `1` and `2` are accepted.  Any other value returns
  `DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE` and leaves the current value
  unchanged.
- The value may only be changed **before the first input is pushed**, or after
  `de265_reset()` once the pending input queues and all in-flight picture work
  are empty.  Otherwise the call returns the new
  `DE265_ERROR_PICTURE_PARALLELISM_BUSY` error and the value is not changed.
- `de265_reset()` keeps the configured parallelism value; it discards the old
  stream's tasks, notifications and output and restarts the worker pool with
  the same number of threads.

Calling-thread constraints
--------------------------

As for every other `de265_*` call, a `de265_decoder_context` must be used from
a single owner thread: pushing data, calling `de265_decode()`, querying state
and retrieving/releasing pictures must be serialized by the application.
The internal worker threads created by `de265_start_worker_threads()` are
managed by the library and only execute picture/CTB tasks.  To decode several
streams concurrently, create one decoder context per thread (the test suite
also exercises two independent contexts on two owner threads).

In-flight reference holding and bounded buffering
------------------------------------------------

The two picture slots are **not** a second, unbounded DPB.  The scheduler keeps
a bounded job window (`DE265_PICTURE_JOB_WINDOW`) in addition to the two
concurrent picture lanes, and allocation still goes through the parameter-set
DPB capacity and the normal `DE265_ERROR_IMAGE_BUFFER_FULL` back-pressure.
When a later-parsed RPS revokes an old reference, images and motion metadata
that are still read by an in-flight picture are retained: the scheduler counts
the DPB images referenced by every queued/active job, so their slots are not
recycled and their reference state is not flipped to unused until the last
reader has finished.  Output that is not consumed keeps the DPB full and
`de265_decode()` reports `DE265_ERROR_IMAGE_BUFFER_FULL` exactly as in the
sequential path; draining pictures and continuing recovers without losing or
duplicating frames.  `de265_reset()` and `de265_free_decoder()` first quiesce
and join in-flight picture tasks (including any test observation barriers), so
no old-stream task can access a reset/new stream's slots.

The feature is implemented in `libde265/picture-scheduler.cc` /
`picture-scheduler.h` and is part of the `de265` static library.  The supported
configuration for mode `2` is fixed parameter sets and dimensions,
single-layer progressive 8-bit Main `YUV420P`, complete well-formed I/P/B
streams and the default image allocator; mode `1` and all other formats keep
their original behaviour.

The command-line demo `examples/picture_parallel_demo.cc <input.h265>` decodes
the same stream with modes `1` and `2` and compares the ordered per-frame PTS
and pixel summaries; it exits non-zero on any mismatch.  The deterministic
scheduling tests in `tests/picture_parallel.cc` (registered as the
`dependency`, `lifetime` and `compat` task groups) compare all pictures and
metadata of `testdata/girlshy.h265` across modes `1/2`, worker counts
`0/2/4` and whole vs. unevenly fragmented input, and pin the dependency/overlap/
ordering behaviour with bounded condition-variable observation handshakes.
Run the whole task gate with:

```
bash task_support/run.sh target
```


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
