# Thor Video Codec 

Implementation of [https://tools.ietf.org/html/draft-fuldseth-netvc-thor](https://tools.ietf.org/html/draft-fuldseth-netvc-thor)

## Build

Windows: Use Visual Studio with build/Thor.sln.

Mac/Linux:

    make -j8

Binaries will appear in the build/ directory.

## Usage

encoder:        Thorenc -cf config.txt -if in.yuv -of str.bit -rf out.yuv -qp N -width [width] -height [height] -f [framerate] -stat out.stat -qp [quant] -n [num frames]

A y4m file can be provided for input, and it will override width, height and framerate values given on the command-line.

decoder:        Thordec str.bit out.dec.yuv

## Pixel-exact protection regions (`-protect`)

Thorenc accepts `-protect mask.txt`, a text map of the form
`THOR_PROTECT_V1 width height frames` followed by `(width/8)*(height/8)*frames`
`0/1` bits (display frame order, raster order).  A `1` keeps one 8×8 luma
unit and its two 4×4 chroma regions pixel-exact through the real block tree,
prediction, exact signed-EG residuals and the protection-aware deblock/CLPF
filters; unprotected areas remain normally lossy.  The new stream adds the
`00 00 54 4c 01` marker before the first sequence header and a per-frame
bitmap after each frame header; Thordec still decodes old streams.

Supported profile: 8-bit I420, dimensions multiple of 8, I/P only, no
reorder/interpolated refs, fixed QP 17..51, CFL/PB-TB split/CDEF off,
deblocking and CLPF allowed.  See [`docs/protect.md`](docs/protect.md) for
the full bit layout and a hand-decodable sample, `tests/protect_cases.c`
for the Residual/Filter/Reference groups and `examples/protect_demo.c` for a
self-contained six-frame demo.  `bash task_support/target.sh` builds and
runs everything and checks the no-protect byte reference.

