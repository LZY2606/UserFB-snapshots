# THOR_PROTECT_V1 protected region extension

This document describes the bitstream extension that lets `Thorenc` keep a
caller-selected set of 8x8 regions pixel exact while every other block is coded
with the ordinary (lossy) Thor tools.  The extension is fully backward
compatible: a protected stream is identified by a small marker in the first
packet, and a decoder that does not understand the marker simply sees an
illegal legacy header and reports an error instead of producing a wrong picture.

## 1. Scope

A protected job is restricted at encode time (and rejected before any output
file is created otherwise):

* 8-bit input and internal bit depth, I420 chroma sampling
* width and height positive multiples of 8
* I/P coding only (`num_reorder_pics=0`), no B frames
* no interpolated references (`interp_ref=0`)
* PB and TB splitting disabled, CFL disabled, CDEF disabled
* fixed QP in 17..51 (no rate control, no delta QP); deblock and CLPF may stay on

When `-protect` is absent the codec is byte-for-byte unchanged, including its
packetization.

## 2. Protection map file

Text file, whitespace separated, no comments:

```
THOR_PROTECT_V1 width height frames
b000 b001 ...        # width/8 * height/8 tokens per frame, frames times
```

* header tag literally `THOR_PROTECT_V1`
* every body token is a single character `0` or `1` (`10`, `01`, ... are illegal)
* exactly `frames * (width/8) * (height/8)` tokens followed by EOF
* raster order inside a frame, frames in display order

A set unit protects the 8x8 luma block at unit coordinates `(ux,uy)` and, for
I420, the two corresponding 4x4 chroma blocks.

## 3. Container / packet marker

The stream keeps the original four-byte big-endian length prefix per packet.
Immediately before the original sequence header in the **first packet**, five
bytes are inserted:

```
00 00 54 4c 01
```

The first two bytes are zero, which can never start a legal legacy sequence
header (its first field is the non-zero frame width), so a legacy decoder
rejects the file.  An extension-aware decoder reads `00 00`, then requires
`54 4c 01`; any other version byte (`01` is the only defined version) is an
error.

## 4. Per-frame bitmap

Right after the unchanged frame header of every frame, the encoder writes the
protection bitmap for that frame: one bit per 8x8 unit, raster order, with no
byte alignment padding between units.  The decoder grows its in-memory map as
frames arrive and uses it to drive the coding tree and the in-loop filters.

## 5. Coding tree behaviour

* Any node whose luma area overlaps a set unit is forced to split until the
  8x8 level.  Nodes larger than 8x8 keep their original split syntax, so an
  unprotected subtree is still coded with the normal size/mode RDO.
* A protected 8x8 leaf does **not** write a super-mode, coefficient or CBF
  syntax element.  It writes the protected leaf syntax described below.
* A protected leaf reuses the existing predictors:
  * intra: every mode advertised by the frame header
  * inter (P frames): single-L0 prediction, one candidate per real reference,
    using the existing motion search; no bipred, no merge/skip
* No transform, quantization, coefficient zeroing or lossy skip is applied to
  a protected leaf.  It codes the exact signed residual `orig - pred` and
  reconstructs `pred + residual == orig` for every Y, U and V sample.
* Candidate selection minimizes the real number of syntax bits.  Ties resolve
  deterministically: intra before inter, then intra mode, then L0 reference
  index, then MV vertical component, then MV horizontal component (all
  increasing).
* The deblock record of a protected leaf stores its real prediction type
  (intra or single-L0 inter) and the real per-plane "residual non zero" flags,
  so edge classification is unchanged.

## 6. Protected leaf syntax

```
ptype                  1 bit      0 = intra, 1 = single-L0 inter
if ptype == 0:
    intra_mode        4 bits     original intra mode number
else:
    ref_idx           2 bits     L0 reference index
    mv_x              se         horizontal MV, quarter-luma units
    mv_y              se         vertical MV, quarter-luma units
residual_y[64]        se x 64    luma residuals, raster order
residual_u[16]        se x 16    U residuals, raster order
residual_v[16]        se x 16    V residuals, raster order
```

Constraints enforced by both sides:

* inter syntax is illegal in an I frame
* `ref_idx` must reference an available real L0 reference
* each MV component must fit in a signed 16-bit integer
* every residual must be in -255..255 and every reconstructed sample in 0..255

## 7. Signed Exp-Golomb (MVs and residuals)

For a signed value `r`:

```
u =  2r - 1   if r > 0
u = -2r       if r <= 0
```

Write `u + 1` as an ordinary binary number, prefixed by
`floor(log2(u + 1))` zero bits.  Equivalently the code word length is
`1 + 2 * floor(log2(u + 1))` bits: `M` leading zeros, a stop bit `1`, then
`M` suffix bits.

Worked examples:

| r | u | u+1 (binary) | code word |
|---|---|--------------|-----------|
| 0 | 0 | 1            | `1` |
| 1 | 1 | 10           | `010` |
|-1 | 2 | 11           | `011` |
| 2 | 3 | 100          | `00100` |
|-2 | 4 | 101          | `00101` |
| 255 | 509 | 111111101 | eight zeros + `111111101` (17 bits) |

## 8. Truncation and error handling

Protected syntax is validated as it is decoded:

* the signed Exp-Golomb reader bounds every code word to 32 leading zeros, so a
  cut packet cannot make the decoder spin or run on indefinitely through zero
  padding
* an unknown extension version, an illegal split on a protected node, an inter
  leaf in an I frame, a bad reference or intra mode, an out-of-range MV or
  residual, or an out-of-range reconstruction all raise a sticky error
* on error the decoder returns a non-zero status without writing a success
  frame; it never treats synthesized padding as a valid picture

The decoder additionally tracks per-packet payload size and dispensed bits
(`stream_t.total_bits`, `stream_t.bits_consumed`, `stream_bits_left`) for
diagnostics; the authoritative truncation guard is the bounded Exp-Golomb and
range validation above, which is independent of the VLC reader's windowed
prefetch behavior.

## 9. In-loop filters

Deblocking and CLPF keep their existing traversal, thresholds, classification
and neighbor reads.  Only the final frame writes are gated through the current
protection map (luma coordinates for Y, chroma coordinates mapped back to the
parent 8x8 unit for U/V):

* a write to a protected sample is suppressed, so its value stays exactly the
  reconstructed original after every filter stage
* the neighboring, unprotected side of the same edge is still updated normally
* protected samples may still be read as filter neighbors, and all filter
  decisions use the true current reconstruction

CDEF is disabled for protected jobs, so no CDEF gating is required.  The final
filtered reconstruction is what enters the reference sliding window, so later
P frames predict from a frame whose protected pixels are exact and whose
unprotected pixels were filtered normally.

## 10. Shared code

`common/protect.h` / `common/protect.c` contain the map parser, coordinate
mapping, residual range checks and signed Exp-Golomb helpers used by both
Thorenc and Thordec, plus the standalone bit writer/reader exercised by the
unit tests.  There is no test-only fork of the codec logic.
