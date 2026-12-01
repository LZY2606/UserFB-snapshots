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

## THOR_PROTECT_V1 region protection

The `-protect <mapfile>` encoder option marks 8x8 luma regions (and the
corresponding two 4x4 chroma regions in I420) whose Y/U/V samples must be
reconstructed bit-exactly.  Everything else keeps the ordinary lossy coding.

### Map file

A whitespace separated text file:

    THOR_PROTECT_V1 <width> <height> <frames>
    <width/8>*<height/8> entries of 0 or 1 per frame, frames in display order

A `1` protects the 8x8 luma cell at that raster position.  The width and
height must match the coded sequence and the frame count must match the
number of coded frames; otherwise the encoder exits before creating any
output.

### Supported configuration

Only 8-bit I420, widths/heights that are multiples of 8, QP in 17..51, I/P
frames (no reordering), no interpolated references, CFL disabled, PB and TB
splitting disabled and CDEF disabled.  Deblocking and CLPF may stay enabled;
they keep their normal calculations but never overwrite protected samples.

### Bitstream layout

Packets keep the original 4-byte big-endian length framing.

* First packet: the five magic bytes `00 00 54 4c 01` are written before the
  legacy sequence header.  A decoder that does not see the magic parses the
  stream exactly as before.
* Every frame packet: the per-frame protection bitmap, one bit per 8x8 cell
  in raster order with no byte padding, immediately follows the regular frame
  header.

### Protected 8x8 leaf syntax

Nodes that overlap a protected cell always split down to 8x8.  Nodes above
8x8 keep the existing split syntax; an 8x8 protected leaf replaces the legacy
super-mode and coefficient body with:

1. One prediction-type bit: `0` intra, `1` inter (inter is illegal in I
   frames).
2. Intra: four bits carrying the original intra mode number.
   Inter: two bits carrying the L0 reference index, then the horizontal and
   vertical motion vectors as signed Exp-Golomb values (quarter-luma-pixel
   units, range -32768..32767).
3. Residuals in raster order: 64 luma, then 16 U, then 16 V signed values.

Signed Exp-Golomb mapping: for residual/MV value `r`, map to
`u = 2r-1` when `r > 0`, otherwise `u = -2r`; write `u+1` in binary prefixed
by `(bitlength(u+1) - 1)` zero bits.  Examples:

| r | u | u+1 | codeword |
|---|---|-----|----------|
| 0 | 0 | 1   | `1`      |
| 1 | 1 | 2   | `010`    |
| -1| 2 | 3   | `011`    |
| 2 | 3 | 4   | `00100`  |
| -2| 4 | 5   | `00101`  |

Residuals are limited to -255..255 and `prediction + residual` must land in
0..255; the decoder rejects out-of-range values instead of clipping.  The leaf
reuses the original intra or single-L0 inter prediction and stores no
transform, quantization, coefficient zeroing or lossy skip.  Deblocking
records retain the real prediction type and a per-plane nonzero-residual flag.

### Hand-decodable mini example

A single intra leaf with mode 0 begins `0 0000` (type bit `0`, then the four
mode bits).  If its first luma residual is `0` it is coded as the single bit
`1`, so the leaf opens with `0 0000 1...` = binary `000001...`.  The
independent byte-oriented writer/reader in `common/protect.c`
(`protect_bw_*`, `protect_br_*`, `protect_se_put/get`) is used by the unit
tests to construct and parse such codewords without the production codec.

### Tooling

* `examples/protect_demo.c` generates six 96x64 moving textured frames, a
  map whose windows cross superblock borders, runs the real encoder/decoder
  and verifies protected fidelity and lossiness elsewhere.
* `tests/protect_cases.c` groups Residual, Filter and Reference checks driven
  by `task_support/driver.c`.

