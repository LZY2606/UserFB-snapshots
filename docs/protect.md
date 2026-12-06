# Thorenc/Thordec `-protect` extension: pixel-exact 8×8 protection units

This document specifies the optional protection extension added to the Thor
codec in this repository.  When Thorenc is invoked with `-protect <mask.txt>`,
every 8×8 luma unit marked `1` in the per-frame text map is carried in the
bitstream as an exact residual block: after decoding, its Y/U/V samples are
bit-identical to the source, while all unprotected areas keep the normal
lossy Thor coding and rate-distortion choices.  Without `-protect` the
encoder produces exactly the original stream (the repository's
`task_support/reference/stream.bit` and `encoder.yuv` stay byte-identical).

The shared implementation lives in `common/protect.c` / `common/protect.h`
(mask parsing, geometry, signed Exp-Golomb, bounded bit IO, exact residual
helpers).  The tree integration is in `enc/encode_block.c`,
`enc/encode_frame.c`, `dec/decode_block.c`, `dec/decode_frame.c`; the filter
guards are in `common/common_frame.c`; packet/magic handling is in
`enc/mainenc.c` and `dec/maindec.c` / `dec/getbits.c`.

## 1. Supported configuration

The protect profile currently supports exactly:

- 8-bit content, `I420` (`-subsample 420`);
- width and height multiples of 8;
- I/P frames only (`-num_reorder_pics 0`, no B frames);
- no interpolated references (`-interp_ref 0`);
- fixed QP in `17..51` (no rate control, no per-block QP delta);
- CFL off (`-enable_cfl_intra 0 -enable_cfl_inter 0`);
- PB/TB splits off (`-enable_pb_split 0 -enable_tb_split 0`);
- CDEF off (`-cdef 0`);
- deblocking (`-deblocking 1`) and CLPF (`-clpf 1`) may stay enabled;
- superblock log2 size 6 or 7 (64 or 128; the tested/demo configuration is
  `-log2_sb_size 6`).

Any other configuration, an unreadable/malformed mask, a header geometry or
frame count that does not match the command line, or a mask with the wrong
number of bits is rejected by Thorenc **before the output bitstream file is
created** (the process exits non-zero).

Example (the demo uses exactly these flags):

```sh
.task-build/Thorenc \
  -if input.yuv -of stream.bit -rf encoder.yuv \
  -width 96 -height 64 -n 6 -qp 32 -log2_sb_size 6 \
  -deblocking 1 -clpf 1 -cdef 0 \
  -enable_cfl_intra 0 -enable_cfl_inter 0 \
  -enable_pb_split 0 -enable_tb_split 0 \
  -num_reorder_pics 0 -interp_ref 0 -max_num_ref 1 -encoder_speed 2 \
  -protect mask.txt
.task-build/Thordec stream.bit decoded.yuv
```

`bash task_support/run.sh baseline` builds the tree and runs the original
six-frame lossy case; `bash task_support/target.sh` builds everything, runs
`tests/protect_cases.c` (groups `Residual`, `Filter`, `Reference`), builds
and runs `examples/protect_demo.c`, re-decodes its stream with Thordec and
runs `task_support/demo_check.c`, and finally compares the no-protect baseline
against `task_support/reference/`.

## 2. Protection map text format

The mask is a text file, parsed with the shared parser
(`protect_map_parse_text` / `protect_map_load_file`):

```
THOR_PROTECT_V1 width height frames
```

followed, **in display-frame order and within each frame in raster order**
(row by row of 8×8 units), by exactly

```
(width/8) * (height/8) * frames
```

bit values, each the single character `0` or `1`.  Whitespace (space, tab,
newline, CR, vertical/form feed) is the only allowed separator; the parser
also accepts densely packed runs such as `10101010`.  Any other character
(including `2`, `,`, letters in the bitmap body) is a hard error.  The header
`width/height/frames` must equal the encoder's `-width`, `-height` and `-n`.

A `1` protects one 8×8 luma unit and the two collocated 4×4 chroma regions
of 4:2:0.  Coordinate mapping used by both the tree and the loop filters:

- luma sample `(x, y)` -> unit `(x >> 3, y >> 3)`;
- chroma sample `(cx, cy)` -> unit `(cx >> 2, cy >> 2)`
  (a chroma 4×4 block covers the same area as one luma 8×8 unit).

For the 96×64 demo geometry each frame has `12 × 8 = 96` units and the file
contains `6 × 96 = 576` bit tokens.  `examples/protect_demo.c` writes a
moving 4×3 window whose column start walks `3..8`; frame 3 first touches
unit column 8, i.e. the x=64 superblock boundary.

## 3. Packet encapsulation and the extension marker

The file keeps the original framing: a sequence of packets, each prefixed by
a **4-byte big-endian payload length** (the existing `flush_all_bits` writer
and `initbits_dec` reader).  With no `-protect` the bytes are unchanged.

For a protect stream the **first packet payload** starts with the 5 marker
bytes

```
00 00 54 4c 01
```

immediately followed by the original sequence header bits.  `0x54 0x4c` is
`"TL"` and the last byte is the extension version (`PROTECT_VERSION = 1`).
The encoder seeds these five bytes at the start of its stream buffer before
`write_sequence_header`; the first `flush_all_bits` therefore emits one
packet whose length covers marker + sequence header + frame 0.  Packets 2..N
contain one frame each as before.

The decoder loads each whole packet into a bounded memory reader
(`stream_t.mem` in `dec/getbits.c`) in protect mode (and for all streams in
the new reader path).  On the first packet it checks the marker:

- marker present with version `1` -> `decoder_info.protect_ext = 1`, skips the
  40 marker bits and parses the sequence header normally; only 8-bit I420 is
  accepted for the extension;
- marker prefix `00 00 54 4c` with a different version byte ->
  `Thordec: unknown protection extension version` and exit non-zero;
- no marker -> the original decode path (old streams keep working).

Because the protect syntax is read from the exact packet bytes with explicit
bounds, a truncated packet or leaf makes the reader latch `oob`/`error` and
the frame decode returns failure; the decoder process exits non-zero instead
of continuing from zero padding.

## 4. Per-frame bitmap placement

After the original frame header (`write_frame_header` / `read_frame_header`,
including the CDEF header bits which are the all-zero "CDEF off" encoding in
the protect profile), the encoder writes the frame's protection bitmap:

```
for uy in 0..height/8-1:
  for ux in 0..width/8-1:
    put_flc(1, mask[frame][uy*width/8 + ux])
```

One bit per unit, MSB-first, **no byte padding**.  The decoder reads the same
number of bits through a `protect_br_t` over the packet and stores the map
frame before walking the coding tree.  The bitmap is therefore carried in the
stream itself; Thordec does not need the `.txt` file.

## 5. Protection inside the real block coding tree

The protection state enters the ordinary recursive superblock tree
(`process_block` / `process_block_dec`), not a side channel:

- At every coding node `(size, y, x)` the shared predicate
  `protect_node_intersects(map, frame, y, x, size)` tests whether the node
  rectangle overlaps any set 8×8 unit.
- A node larger than 8×8 that intersects the map **must split to 8×8**.  The
  encoder emits the **original split syntax** for that node
  (`write_super_mode(..., split_flag=1, encode_this_size)`), including the
  context-dependent VLC remapping and the inverted flag used for partial edge
  nodes; the decoder consumes it with the ordinary `decode_super_mode` and
  requires `split_flag == 1` for a protect node (a non-split signal is an
  illegal split error).  The four children are recursed in the same order as
  the upstream code (top-left, bottom-left, top-right, bottom-right).
- An 8×8 node whose unit is set is a **protected leaf**.  It does not write
  the old super-mode / CBP / transform-coefficient body.  The new leaf syntax
  (section 6) replaces it directly.
- 8×8 nodes and all subtrees that do not intersect the map run the original
  size/mode/RDO selection untouched, including the stream-position
  save/rewind and compact reconstruction buffers.

The protected leaf reuses the codec's own prediction:

- **Intra (I frames, and intra candidates in P frames):** every mode allowed
  by the frame header (`frame_info.num_intra_modes`, i.e. 4 or 10; mode
  numbers 0..3 or 0..9) is evaluated with the same `make_top_and_left` +
  `get_intra_prediction` calls and the current reconstructed neighbours.
  Chroma uses the same mode on the 4×4 U/V blocks.  CFL is disabled so no
  `improve_uv_prediction` is applied.
- **Inter (P frames only):** for each real L0 reference
  (`frame_info.ref_array[r] >= 0`; interpolated refs do not occur in the
  supported profile), the original 8×8 motion search
  (`motion_estimate`, same predictor `get_mv_pred`, same search settings and
  `encoder_speed`) is run; the predictor MV and the search-best MV are the
  complete 8×8 candidates for that reference.  Prediction is produced with
  `get_inter_prediction_yuv` exactly as for a normal 8×8 P block (quarter
  luma pel MVs, the same chroma MV scaling/filtering and sign convention).

For every candidate the exact residual `r = original_sample - prediction_sample`
is computed for the 64 Y + 16 U + 16 V samples, and the **real bit count of
the new syntax** is summed with `protect_leaf_bits` (fixed fields plus the
signed Exp-Golomb lengths of all 96 residuals).  The candidate with the fewest
bits wins; ties are broken lexicographically by

1. intra before inter (`pred_type` 0 < 1);
2. intra mode number ascending;
3. L0 reference index ascending;
4. MV vertical (`mvy`) ascending;
5. MV horizontal (`mvx`) ascending.

Candidate trials only fill stack/heap prediction and residual buffers; they
never write the reconstructed frame, the deblock records or the bitstream.
Only the winning leaf is serialized, its reconstruction is committed into
`encoder_info.rec`, and its 4×4-grid deblock records are written.  Thus no
losing trial can leave content behind, and a protected leaf's reconstruction
is visible to the next leaf's intra neighbour prediction immediately (the
tree traversal order is identical on encode and decode).

The leaf reconstruction is `prediction + residual` with an explicit
`0..255` check (`protect_apply_residual`); the encoder's residual is by
construction `source - prediction`, so the committed samples are exactly the
source (the encoder's own PSNR is infinite for fully protected frames).  There
is no transform, quantization, coefficient zeroing, lossy skip, QP lowering
or export-time paste of the original picture.

Deblock records (`deblock_data_t` for the four 4×4 entries of the unit) keep
the **real prediction type** (`MODE_INTRA` / `MODE_INTER`), the real MV and
reference for inter, `size = 8`, `tb_split = 0`, `pb_part = PART_NONE`, and
`cbp.y/u/v` set from whether each plane's residual is non-zero.  These feed
the unchanged deblock thresholds/classification and the CLPF skip logic.

After the whole frame tree, deblocking and CLPF run with the map (section 7);
the final reconstructed frame is padded and placed in the sliding reference
window exactly as in the original codec, so later P frames reference the
filtered, protection-exact result with no drift.

## 6. Protect leaf bit syntax

All multi-bit fields are MSB-first.  The leaf starts immediately after the
ancestor split syntax of the tree (and after the frame bitmap for the first
leaf of a frame).

| Field | Width | Meaning |
|---|---|---|
| `pred_type` | 1 | `0` = intra; `1` = single L0 inter |
| `intra_mode` | 4 | original intra mode number (`intra_mode_t`, 0..9); only when `pred_type = 0`; must be `< num_intra_modes` and `< 10` |
| `ref_idx` | 2 | L0 reference index; only when `pred_type = 1`; must be `< num_ref` and the reference must be real |
| `mvx` | signed EG | absolute horizontal MV in quarter luma pixels; must fit int16 |
| `mvy` | signed EG | absolute vertical MV in quarter luma pixels; must fit int16 |
| `res_y[0..63]` | signed EG × 64 | luma residuals in raster order (8 rows × 8) |
| `res_u[0..15]` | signed EG × 16 | U residuals in raster order (4×4) |
| `res_v[0..15]` | signed EG × 16 | V residuals in raster order (4×4) |

There is no padding after the leaf; the next leaf or the post-tree CLPF
syntax follows immediately.  The 4-bit mode and 2-bit ref are fixed-width
even though the rest is Exp-Golomb; the encoder counts the exact bits of
this layout for RDO candidate selection and both sides use the shared
`protect_leaf_write` / `protect_leaf_read` (the unit tests additionally
construct leaves with an independent writer).

### Signed Exp-Golomb (MV and residuals use the same code)

For a signed integer `r`, map it to an unsigned code number `u`:

```
r > 0  -> u = 2r - 1
r <= 0 -> u = -2r            (so r = 0 -> u = 0)
```

Then write the binary representation of `u + 1` and prefix it with
`bit_length(u+1) - 1` zero bits.  Equivalently this is ordinary Exp-Golomb
order 0 of `u` with the standard H.264-style signed mapping
(`u = 0 -> r = 0`, `u = 1 -> +1`, `u = 2 -> -1`, `u = 3 -> +2`,
`u = 4 -> -2`, ...).

Examples:

| `r` | `u` | `u+1` binary | code bits | length |
|---:|---:|---|---|---:|
| 0 | 0 | `1` | `1` | 1 |
| +1 | 1 | `10` | `010` | 3 |
| -1 | 2 | `11` | `011` | 3 |
| +2 | 3 | `100` | `00100` | 5 |
| -2 | 4 | `101` | `00101` | 5 |
| +127 | 253 | `11111110` | `0000000111111110` | 15 |
| -128 | 256 | `100000001` | `00000000100000001` | 17 |
| +255 | 509 | `111111110` | `00000000111111110` | 17 |
| -255 | 510 | `111111111` | `00000000111111111` | 17 |

Residuals are restricted to `[-255, 255]`; the decoder rejects any other
value.  It also rejects `prediction + residual` outside `[0, 255]`
(`protect_apply_residual` returns an error and writes nothing) — the decoder
never clips to hide a corrupt stream.  Truncated codes, illegal modes/refs,
inter leaves in I frames, unknown marker versions and non-split protect nodes
all make Thordec return non-zero.

### Hand-decodable sample

The following is a real leaf produced by the shared writer for an **I-frame
intra leaf, mode 0 (DC)**, with a hand-chosen residual vector

```
res_y[0..4] = { 0, +1, -1, +2, -2 },  res_y[5..63] = 0,
res_u[0..15] = 0,  res_v[0..15] = 0.
```

Its 113 bits pack into 15 bytes:

```
05 32 17 FF FF FF FF FF FF FF FF FF FF FF 80
```

Bit-by-bit decode (MSB first; spaces only for readability):

```
0                 pred_type = 0 (intra)
0000              intra_mode = 0
1                 res_y[0]  r= 0
010               res_y[1]  r= +1
011               res_y[2]  r= -1
00100             res_y[3]  r= +2
00101             res_y[4]  r= -2
1 1 1 ... (91 times)  res_y[5..63] = 0, then all U/V residuals = 0
```

The first three bytes `05 32 17` contain the header and the first five
non-zero-ish codes exactly as traced above; bytes `0xFF` are the runs of
`1` codewords for zero residuals; the final `0x80` carries the last zero
residual's `1` in its MSB (113 bits = 14 full bytes + 1 bit).  With a
hand-computed DC prediction of 128 for every sample, the first luma outputs
are `128, 129, 127, 130, 126, 128, ...`; the decoder reconstructs the block
as `prediction + residual` and writes those samples into the frame.

For reference, an inter leaf with `ref_idx = 0`, `mvx = +16`, `mvy = -20`
encodes the two MVs as `00000100000` (+16) and `00000101001` (-20); after
`pred_type=1` and `ref_idx=00` the stream begins
`1 00 00000100000 00000101001 ...`, i.e. the first bytes `80 80 14 ...`.

## 7. Loop filters respect the protection map

The filter traversal, edge ordering, thresholds, classification and
arithmetic are unchanged; only the final store onto a protected sample is
suppressed.

- Deblock luma (`deblock_frame_y_lbd`) keeps the original vertical-then-
  horizontal 4×4-edge scan, the `d` activity metric, `beta/tc` tables, MV/CBP/
  intra classification and the delta formulas.  Each of the four sample
  writes per filtered edge line goes through `protect_deblock_write_y`, which
  checks `protect_sample_plane(..., PROTECT_PLANE_Y, x, y)` at the **real
  destination coordinate**.  Deblock chroma (`deblock_frame_uv_lbd`) does the
  same with `PROTECT_PLANE_U/V` in chroma coordinates.
- A protected side does not block updates on the other side: for an edge
  between a protected and an unprotected unit, the unprotected samples are
  still written with the computed delta while the protected writes are
  skipped.  All reads (activity metrics, p/q samples, neighbour values) use
  the current real reconstructed frame, so filtering is never computed on a
  pre-filter copy and then overlaid.
- CLPF (`clpf_frame_lbd`) keeps its enable bits, strength/damping RDO and
  neighbour calculations; the filtered block is computed into the existing
  compact cache and the cache-to-frame copy-back goes through
  `protect_clpf_copy`, which skips protected destination samples (coordinates
  are recovered from the destination pointer relative to the plane base).
  Protected pixels remain readable as CLPF neighbours.  Chroma uses the
  mapped 4×4 regions.
- CDEF is disabled for protect streams: the encoder does not run it
  (`-cdef 0`), its frame-header parameters are the zero encoding (still parsed
  for bit alignment), and the decoder skips the CDEF application when
  `protect_ext` is set.

After each filter stage every protected domain is pointwise equal to the
source (the protected leaves were exact and no filter write touched them);
non-protected regions are filtered normally.  The final reconstructed frame
continues into the original reference sliding window, so a later P frame
predicts from the same protected-exact, filtered result on both encoder and
decoder.

`tests/protect_cases.c` exercises the filter guards directly on hand-built
16×16 images with a `[[0,1],[1,1]]` unit mask (adjacent protected and
unprotected units, luma and chroma, vertical and horizontal edges) and on a
moderate-contrast checkerboard for CLPF at strengths 4 and 1, plus a NULL-map
control proving the filters still update unprotected frames.

## 8. Test and demo entry points

- `tests/protect_cases.c` defines `task_cases[]` / `task_case_count` and is
  linked by `task_support/driver.c` (no `main`).  The driver requires the
  three groups `Residual`, `Filter`, `Reference` with non-zero checks and
  prints the `GROUP ... COMPLETE` / `TARGET_COMPLETE` lines that
  `task_support/run.sh target` greps for.
  - `Residual`: an independent test-side bit writer and hand-computed
    predictions construct leaves; the shared reader is checked for zero and
    ±extreme codes, canonical bit strings and bytes, mid-byte/cross-byte
    codewords, Y/U/V and raster order, inter MV coding, strict range
    rejection, truncation/illegal mode/ref/MV rejection and all mask parser
    error paths plus geometry mapping.
  - `Filter`: the hand deblock/CLPF reference images described above.
  - `Reference`: real `.task-build/Thorenc` / `.task-build/Thordec` runs on
    generated six-frame 96×64 moving coloured texture with fine text and a
    mask crossing the x=64 boundary, comparing encoder vs decoder and
    protected vs source with first frame/plane/coordinate diagnostics; plus
    all-zero map (lossy, no protected samples), all-one map (whole sequence
    pixel-exact through deblock+CLPF), the no-`-protect` old stream (no TL
    marker, enc==dec, lossy), bad masks/bad QP rejected before output creation,
    and truncated / unknown-version streams rejected by Thordec.
- `examples/protect_demo.c` is standalone C99 (no third-party code) and is
  compiled by `task_support/target.sh`.  It generates the six frames and
  moving mask itself, runs the real encoder/decoder with the required flags,
  saves `input.yuv mask.txt stream.bit encoder.yuv decoded.yuv`, locates the
  tools next to its own binary (or via `THORENC`/`THORDEC`), and checks
  lengths, marker bytes, encoder/decoder equality and per-sample protected
  fidelity.  `task_support/demo_check.c` then independently re-decodes the
  saved stream and validates the same invariants.

## 9. Compatibility summary

- No `-protect`: no marker, no bitmap, no new leaf syntax; encoder output is
  byte-identical to the seeded reference and the decoder uses the original
  syntax path (the bit reader was extended with a memory-backed bounded mode
  that serves the same MSB-first bits for all packets).
- Protect stream v1: marker `00 00 54 4c 01` on packet 0, per-frame
  uncompressed-in-time bitmap after each frame header, forced 8×8 split for
  intersecting nodes, and the section 6 leaf syntax for protected units; the
  decoder rejects malformed new-path data with non-zero status.
