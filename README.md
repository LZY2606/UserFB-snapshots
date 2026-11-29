[![Linux](https://github.com/Matroska-Org/libmatroska/actions/workflows/linux.yaml/badge.svg)](https://github.com/Matroska-Org/libmatroska/actions/workflows/linux.yaml)
[![Windows](https://github.com/Matroska-Org/libmatroska/actions/workflows/windows.yaml/badge.svg)](https://github.com/Matroska-Org/libmatroska/actions/workflows/windows.yaml)
[![macOS](https://github.com/Matroska-Org/libmatroska/actions/workflows/macos.yaml/badge.svg)](https://github.com/Matroska-Org/libmatroska/actions/workflows/macos.yaml)
[![GCC10](https://github.com/Matroska-Org/libmatroska/actions/workflows/linux-gcc10.yaml/badge.svg)](https://github.com/Matroska-Org/libmatroska/actions/workflows/linux-gcc10.yaml)

# libmatroska
a C++ library to parse and create Matroska files

# Building and installing
## Building and installing the library

libmatroska is based on `cmake`. It requires a C++ compiler compatible
with the C++14 standard as well as
[libebml](https://github.com/Matroska-Org/libebml). This means that
the normal build process consists of the usual steps:

1. Create a build directory: `mkdir build ; cd build`
2. Generate the make file: `cmake ..`
3. Compilation: `make`
4. Installation (run this as root): `make install`

## Customizing what's build with options

By default only a static library is built.

This library supports the usual `cmake` options for specifying
installation paths (e.g. `-DCMAKE_INSTALL_PREFIX=/opt/libmatroska`). The
following additional `cmake` options are supported:

* `-DEbml_DIR=/path/to/libebml` — if `libebml` was installed in a
  non-default location, you have to tell `cmake` where to find
  it. Point this variable to the directory containing the
  `EbmlConfig.cmake` file.
* `-DDISABLE_PKGCONFIG=YES` — don't generate and install the
  `libebml.pc` package configuration module for `pkg-config`
* `-DDISABLE_CMAKE_CONFIG=YES` — don't generate and install the
  package configuration module for `cmake`
* `-DBUILD_SHARED_LIBS=YES` — build the shared library instead of the
  static one (default: no)

## Code of conduct

Please note that this project is released with a [Contributor Code of Conduct](CODE_OF_CONDUCT.md). By participating in this project you agree to abide by its terms.

# CodecState tracking in the Cues

A player seeking on a sparse Matroska Cue needs the `CodecState` that was in
effect at the seek point, but the `BlockGroup` carrying that state is not
necessarily a Cue entry itself. `KaxCues` can track the per-track
`CodecState` inheritance for you and emit the matching `CueCodecState`
(and `CueBlockNumber`) on every indexed block.

The mode is opt-in and must be selected before the first
`AddBlockBlob()` call and before the first `KaxCluster::Render()` call;
enabling it too late returns `false` and keeps the legacy behaviour. The
legacy behaviour and output are unchanged when tracking stays disabled.

```cpp
using namespace libmatroska;

KaxCues aCues;
aCues.SetGlobalTimecodeScale(TimecodeScale);
if (!aCues.SetCodecStateTracking(true)) {
  // too late: a block was already registered or a cluster already rendered
}

// register the blocks that must become Cue entries, exactly as before;
// state-carrying BlockGroups do not need to be registered
aCues.AddBlockBlob(anIndexedBlob);

// render every involved cluster; both the direct KaxBlockGroup path and
// the KaxBlockBlob path are handled, and clusters may be rendered more
// than once (e.g. when relocating the output): all cue addresses are
// rebuilt from the source objects each time
aCluster.Render(anOutput, aCues);

aCues.Render(anOutput); // sorted CuePoints, ready for the file
```

Every successfully rendered `BlockGroup` updates the state in effect for its
track, whether it is indexed or not. The state of a group applies from that
group itself until the next state-carrying group of the same track;
`SimpleBlock`s inherit the state active at their physical position.
`CueCodecState` stores the position of the state element's EBML ID, relative
to the Segment data start (`0` when the track never had a state, in which
case the element is omitted as the format default). `CueBlockNumber` is the
1 based physical position of the block inside its Cluster, a laced group
counting as a single block.

On the reading side, `GetDecodePosition()` works only from the Cue elements
already read in: it returns the `KaxCueTrackPositions` of the requested track
whose time is not later than the requested time (nanoseconds, like
`GetTimecodePoint()`), breaking ties on the earlier physical media position,
or `nullptr` when there is no earlier entry.

```cpp
const KaxCueTrackPositions * aPosition =
  aParsedCues.GetDecodePosition(aTimecodeNs, aTrackNumber);
if (aPosition != nullptr) {
  const uint64 aClusterPosition = aPosition->ClusterPosition();
  const uint64 aBlockNumber     = aPosition->BlockNumber();
  // 0 means "no state before this point"; the stored value is a Segment
  // relative position pointing at the active CodecState element
  const uint64 aCodecStatePosition = aPosition->CodecStatePosition();
}
```

