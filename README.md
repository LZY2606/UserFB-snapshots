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

## Palette mode

`-palette 1` enables an optional palette block mode for 8-bit 4:4:4 I/P
streams (requires `num_reorder_pics=0`, `interp_ref=0`, `-cdef 0`).  It codes
complete 8x8, 16x16 and 32x32 leaves as a small table plus an indexed map,
with escapes for out-of-table colours, and keeps the ordinary prediction,
transform and quadtree-split decisions in the rate-distortion search.  The
default `-palette 0` produces a byte-identical legacy bitstream.  The format,
the per-picture colour cache transaction rules and a parseable hex example are
documented in [doc/palette.md](doc/palette.md).


