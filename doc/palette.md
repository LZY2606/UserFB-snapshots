# Thor Palette Mode (`-palette 1`)

This document specifies the palette (PAL) block coding extension added to the
scalar Thor implementation.  It is a lossless, index-based coding mode for
small, repeat-colored interface/screen content: a small per-block color table
plus a raster index map replaces prediction/transform/residual coding for
selected leaf blocks.  The existing intra/inter prediction, transform
residual coding and quadtree split selection are all retained; palette is
just one more RDO candidate that competes on equal footing.

Default `-palette 0` changes **no bitstream byte and no decoder result**: the
encoder never emits the extension prefix or the new block flag, and the
provided five-frame legacy baseline is byte-identical to the fixed old
implementation (`task_support/legacy.bit` / `legacy.yuv`, checked by
`task_support/run.sh`).

## 1. Supported configuration

The first revision is intentionally narrow.  `-palette 1` is accepted only for:

- 8-bit internal/input bit depth (`-bitdepth 8 -input_bitdepth 8`);
- 4:4:4 chroma (`-subsample 444`), so every pixel is a Y/U/V triplet and the
  palette index is shared by all three components;
- I pictures and P pictures (with `num_reorder_pics=0`, i.e. no B/reorder
  pictures);
- `-interp_ref 0`;
- `-cdef 0` (CDEF disabled); deblocking and CLPF may be enabled.

Any other combination makes `Thorenc` print an error and return exit code 2
**before opening the output file**.  The decoder recognizes the versioned
container regardless of the encoder gate and rejects unknown magic/version or
unknown feature bits with a nonzero exit.

Palette blocks are complete square quadtree leaves of size **8, 16 or 32**
pixels.  Larger leaves (64/128) and the 4x4 minimum partition are not palette
blocks.

All multi-bit fields below are packed **most-significant bit first**, exactly
like Thor's `put_flc`/`get_flc` fields; multi-byte integers are big-endian.
The index map and table are traversed in block raster order (top row first,
left to right).

## 2. Container prefix and packet framing

The ordinary Thor file is a sequence of packets, each prefixed by a 4-byte
big-endian payload length (the existing outer framing).  The sequence header
lives in the first packet together with the first (I) frame.

When palette is enabled, the **first packet payload** begins with six
byte-aligned extension bytes immediately before the unchanged original
sequence-header bitstream:

| bytes | value | meaning |
|-------|-------|---------|
| 0–1 | `00 00` | marker high bytes; a legal legacy sequence header starts with the 16-bit width (a multiple of 8, ≥ 8), so `0x0000` cannot be a valid old width |
| 2–3 | `54 50` | ASCII `"TP"` magic |
| 4 | `01` | extension format version (only `1` accepted) |
| 5 | `01` | feature flags; bit 0 = palette mode present; reserved bits 1–7 must be zero |

The outer 4-byte packet length **includes these six extension bytes**.  No
prefix is added to later packets.

`Thordec` peeks the first 16 payload bits: if they are not `0x0000` it parses
the stream as the legacy format (zero bytes consumed by the peek).  If they
are `0x0000` it consumes the six prefix bytes, validates magic/version/flags,
sets the internal `palette` flag, and then parses the original sequence header
from the following bit position.  A `00 00` start with unknown magic/version
or reserved feature bits is a hard error (nonzero return), never a fallback to
width 0.

## 3. Block-level syntax

The quadtree/super-mode syntax is unchanged.  In a palette-enabled stream the
decoder learns `palette` from the container prefix; the extra block flag is
only present at eligible leaf nodes (size 8/16/32).

### 3.1 Signaling position

For an **I frame**, the existing 1-bit split flag is emitted at sizes
16/32/64 (`1` = split into four children, `0` = leaf); at size 8 there is no
split bit (an 8x8 is always a leaf).  For a **P frame**, the existing
super-mode VLC codes split vs SKIP/INTER/MERGE/BIPRED/INTRA with the same
context permutation and empty-slot adjustments as today; a palette candidate
uses the same code bits as an ordinary intra leaf (it is classified as intra
for deblocking).

Immediately after that existing super-mode/split signaling, and only when the
sequence uses the palette extension and the leaf size is 8/16/32, the encoder
writes one bit:

```
u(1) palette_flag
```

- `palette_flag = 0`: the block continues with the ordinary mode syntax
  (intra mode + CBP + transform coefficients, or the usual inter/skip data).
  This bit is written for **every** eligible leaf in a palette-enabled
  stream, including all ordinary candidates that win.
- `palette_flag = 1`: the preceding super-mode prefix is the intra/leaf
  selection and **no** intra-mode/CBP/coefficient/MV syntax follows; the
  palette payload of §3.2 follows instead.

The palette candidate participates in the normal RDO comparison with its
real coded bit count and its true reconstruction distortion (which is zero
for the palette coding itself).  It is never forced, and the split-vs-whole
decision and all ordinary candidates remain in the competition.

### 3.2 Palette payload

```
u(3) K_minus_1                 # K = K_minus_1 + 1, therefore 1 <= K <= 8
# --- K table entries, in table order t[0] .. t[K-1] ---
for j = 0 .. K-1:
    u(1) table_cache_hit
    if table_cache_hit == 1:
        u(4) cache_position   # 0..15; must be < current cache count
    else:
        u(24) triplet         # Y(8), U(8), V(8) in that order
# --- index map, S*S pixels in raster order ---
w = ceil(log2(K+1))            # K=1 -> 1; K=2,3 -> 2; K=4..7 -> 3; K=8 -> 4
for p = 0 .. S*S-1:
    u(1) prediction_hit
    if prediction_hit == 0:
        # hit: the coded symbol is the derived prediction index; no index bits
    else:
        u(w) index            # 0..K-1 selects t[index]; value K means escape
        if index == K:
            u(24) literal     # original Y/U/V triplet of this pixel
```

Note the two hit flags use opposite polarities by design:

- **Table entry** hit bit `1` means "found in cache, a 4-bit position
  follows"; `0` means "miss, a literal 24-bit triplet follows".
- **Pixel** prediction hit bit `0` means "prediction hit, only this one bit
  was coded"; `1` means "miss, the `w`-bit index (and possibly a 24-bit
  literal) follows".

### 3.3 Palette construction (encoder)

For a candidate block the encoder counts every Y/U/V triplet over the S*S
pixels (the three components jointly select one color).  It sorts all distinct
triplets by:

1. occurrence count descending;
2. ties: Y ascending, then U ascending, then V ascending (lexicographic).

The palette is the first `K = min(8, number_of_distinct_colors)` entries of
that order; `1 <= K <= 8` and entries are mutually distinct.  Any pixel whose
triplet is not in the selected table is coded as an escape with its original
24-bit value.  When a block has at most 8 distinct colors there are no escape
pixels by construction; escapes occur for blocks with more than 8 distinct
triplets (e.g. eight dominant pane colors plus rare speck colors).

### 3.4 Index prediction

For each pixel in raster order the decoder (and encoder bit decision) derives
a prediction index from already decoded symbols:

```
pred = 0
if x > 0 and symbol(left neighbor) is a non-escape table index:
    pred = symbol(left)
else if y > 0 and symbol(top neighbor) is a non-escape table index:
    pred = symbol(top)
else:
    pred = 0
```

An escape pixel stores the special symbol `K` (one past the last table index)
and is **never** used as a prediction for a later neighbor: a left/top
neighbor whose symbol is `K` is treated as "no non-escape index" and the rule
falls through to the other neighbor, then to 0.  For a hit pixel the decoded
index is exactly `pred`; for a miss the explicit `w`-bit index is read
(`0..K-1` table entry or `K` escape).  The field width `w` can represent `K`
for every supported K (e.g. K=3 uses 2 bits with escape code `3`; K=4 uses 3
bits with escape code `4`; K=8 uses 4 bits with escape code `8`).

The palette reconstruction is exactly the original triplets, so the mode is
**lossless before the in-loop filters**.  Palette blocks are placed into the
normal reconstructed picture; deblocking classifies them as intra blocks
(no motion vectors are written to inter candidate state), and deblocking and
CLPF run in the original order.  CDEF is disabled in the supported
configuration.  Later P frames reference the filtered reconstructed picture
through the existing reference-frame path exactly as for ordinary intra blocks.

## 4. The 16-entry committed color cache

Each picture maintains a cache of at most 16 committed colors, ordered
front-to-back with the most recently committed block's table first.  The cache
is cleared at the start of every picture (encoder `encode_frame`, decoder
`decode_frame`).  Ordinary (non-palette) blocks do not touch it.

### 4.1 Table coding relative to the block-start cache

While coding a palette block's **table**, each entry is coded against the
cache state at the start of that block (`cache_start`); the cache is treated
as read-only while the whole table is decoded.  If the entry equals a cached
color at position `p` (`0 <= p < cache.count`), it is coded `1` + `u(4,p)`;
otherwise `0` + the 24-bit triplet.  Cache entries are unique.

The decoder does not modify the cache while reading the table or index map.
Only after the entire block syntax has been parsed and validated and its
pixels have been written into the reconstructed frame does it commit the
table.  "Cache and pixels commit together after a complete valid block."

### 4.2 Commit rule

When a palette leaf is finally committed (the block is part of the selected
tree), the new cache is:

```
new_cache = table[0], table[1], ..., table[K-1]          (in table order)
          ++ old_cache entries whose color is not in table (old order)
          truncated to 16 entries
```

Equivalently: prepend the block's table in table order, then append the old
cache entries that are not duplicated by any table entry, keeping the first
16.  Table colors already present in the old cache move to the front in table
order; duplicates are removed.

### 4.3 Transaction boundaries with the quadtree search

The cache must follow the **committed selected leaf sequence**, not the order
in which search functions happen to be called.  The encoder integrates this
with the existing bitstream rewind mechanism:

- At every `process_block` node the encoder takes a full snapshot of the
  cache at node entry (`block_info.palette_cache_start`).  RDO trial
  encodings (including palette candidates) only read that snapshot for table
  bit counting and never mutate the live cache; their bits are rewound as
  today.
- The speculative split branch (the pre-split recursion for I frames and
  large nodes, and the speed-2 top-down split for 16x16 P nodes) may commit
  palette tables from child leaves while it is evaluated.
- If the whole-node candidate wins the RDO comparison, the encoder rewinds the
  bitstream to the node entry and **restores the cache snapshot** before the
  single final whole-block write; the winning palette block then codes against
  the true block-start cache and commits once.  Tables from the abandoned
  split branch therefore cannot affect later blocks.
- If the split branch wins, its child commits are the real selected sequence
  and remain; earlier selected sibling sub-blocks are visible to later
  siblings through the shared cache (table cache hits are counted in the RDO
  bit cost).
- The multi-QP search path (`max_delta_qp`, not used by the supported
  configuration) snapshots/restores the cache around the QP trial loop as
  well.

The decoder has no speculative search: it walks the single transmitted tree
in the same depth-first quadrant order as the encoder
(TL `(y+0,x+0)`, BL `(y+h,x+0)`, TR `(y+0,x+h)`, BR `(y+h,x+h)`), and each
palette block commits exactly once after validation.  Encoder and decoder
therefore observe the same committed leaf string.

A read-only observer trace (`palette_observer` in `common/palette.h`) records
encode/decode events, per-table hit positions, commits and restores;
`tests/palette_checks.c` uses it to observe real big-block-vs-split
competition and transaction behavior without replacing the encoder path.

## 5. Error handling

The new parse path returns a nonzero code instead of continuing with a zero
block or out-of-bounds access:

| code | condition |
|------|-----------|
| `PALETTE_ERR_TRUNC` (-1) | not enough bits for a field (the production Thor reader adapter also bounds palette reads by the packet declared payload length) |
| `PALETTE_ERR_RANGE` (-2) | K outside 1..8 or an index larger than K (including an illegal `w`-bit value) |
| `PALETTE_ERR_CACHE_POS` (-3) | a cache-hit position `p >= cache.count` |
| `PALETTE_ERR_DUP_TABLE` (-4) | two decoded table entries are equal |
| `PALETTE_ERR_SIZE` (-5) | block size not in {8,16,32} or unsupported pixel geometry/depth |
| `PALETTE_ERR_IO` (-6) | adapter failure / bad arguments |

The decoder propagates these through `read_block` → `decode_block` →
`process_block_dec` → `decode_frame` → `main`, which prints a diagnostic and
exits nonzero.  No cache commit or pixel write happens for a block whose
syntax is incomplete/invalid.  The syntax tests exercise truncated payloads at
several cut points, invalid cache positions, duplicate tables and
out-of-range indices.

## 6. Minimal independently parseable hex example

The following 234-byte file is a complete standalone packet produced by the
production `common/palette.c` encoder and verified by `Thordec` (the
`syntax/doc_minimal_hex_packet` test regenerates it, decodes it through the
real decoder entry and checks every reconstructed triplet).  It encodes a
32x32 8-bit I444 picture (`width=height=32`, `log2_sb_size=5`, one 32x32
superblock), `-cdef 0`, deblock/CLPF off, with one 32x32 palette leaf whose
source has eight 8x8 pane colors plus two unique speck pixels, so `K=8`,
`w=4` and two escape pixels are present.

```
00 00 00 e6 00 00 54 50 01 01 00 20 00 20 b8 00
c2 03 48 00 00 00 00 3d 01 01 e0 c8 40 c8 2d 2d
64 20 3c 20 08 19 19 0e b8 08 06 96 91 e3 c3 21
02 a0 20 02 60 22 00 02 00 26 02 20 00 20 02 60
22 00 63 ff ff fc 20 02 60 22 00 02 00 26 02 20
00 20 02 60 22 00 02 00 26 02 20 00 20 02 60 22
02 20 28 02 e0 24 00 02 80 2e 02 40 00 28 02 e0
24 00 02 80 2e 02 40 00 28 02 e0 24 00 02 80 2e
02 40 00 28 02 e0 24 00 02 80 2e 02 40 24 02 c0
2a 02 00 00 2c 02 a0 20 00 02 c0 2a 02 00 00 2c
02 a0 20 00 02 c0 2a 02 00 00 2c 02 a0 20 00 02
c0 2a 02 00 00 2c 02 a0 20 02 00 26 02 20 28 00
02 60 22 02 80 00 26 02 20 28 00 02 60 22 02 80
00 26 02 20 28 00 02 60 22 02 81 80 bd eb c0 02
60 22 02 80 00 26 02 20 28 00
```

(The above is the exact 234-byte file `.task-build/palette_doc_example.bit`
regenerated by the test; the final short row is the packet tail.)

Parse landmarks (byte offsets are file offsets):

- `00 00 00 e6`: outer packet length = 230 payload bytes; the whole file is
  4 + 230 = 234 bytes.
- Bytes `04..09`: extension prefix `00 00 54 50 01 01`.
- From byte `0x0a` the original sequence header is packed MSB-first:
  width `0x0020` = 32, height `0x0020` = 32, `log2_sb_size=5`
  (top 3 bits of byte `0x0e = b8` = `101`), pb/tb split enables `1,1`,
  one reference, `interp_ref=0`, no delta QP, deblock/CLPF/contexts off,
  no bipred, no QM matrix, subsample code `11` = 444 (top 2 bits of byte
  `0x10 = c2`), `num_reorder_pics=0`, CFL intra=1/inter=0, 8-bit depth.
- The I-frame header follows: frame type I (`0`), QP 26
  (`00011 010` across `0x17=03` and `0x18=48`), 4 intra modes, frame
  number 0, and the 18 zero CDEF parameter bits (CDEF off).
- The tree bits are `split=0` for the single 32x32 I leaf and
  `palette_flag=1`.
- The palette payload starts at payload bit 155 (file byte `0x17`, bit 3):
  the first field `K-1` is `111` → **K=8**.  The cache is empty, so each
  table entry is a miss (`0`) followed by 24 bits; the first literal is
  `80 80 f0` (the most frequent tied color after the count/lex sort).
  The index map then uses `w=4`; the two rare speck triplets appear as
  escape symbols with their 24-bit literals (e.g. the packed `ff ff ff`
  around file offset `0x44`, and `0b de bc` around `0xd8`).

A minimal independent parser can therefore: read the 4-byte length, verify
the six prefix bytes, skip/parse the standard Thor sequence and frame
headers (or simply locate the palette payload using the field accounting
above), then decode §3.2 with an initially empty cache and verify that the
reconstructed 32x32 Y/U/V planes equal the test source.

## 7. Build and test

The new public module is `common/palette.c` / `common/palette.h`, added to
`COMMON_SOURCES` in the Makefile and linked into both `Thorenc` and
`Thordec`.  All other core changes are in the original modules
(`enc/mainenc.c`, `enc/strings.c`, `enc/mainenc.h`, `enc/encode_block.c`,
`enc/write_bits.c`, `enc/encode_frame.c`, `dec/maindec.c`, `dec/maindec.h`,
`dec/read_bits.c`, `dec/read_bits.h`, `dec/getbits.c`, `dec/getbits.h`,
`dec/decode_block.c`, `dec/decode_block.h`, `dec/decode_frame.c`,
`dec/decode_frame.h`, `common/types.h`).

```bash
bash task_support/run.sh target
```

builds the scalar codec (`ARCH=generic` with the task portability include),
builds `tests/palette_checks.c` with `task_support/driver.c`, and runs the
four registered groups `syntax`, `commit`, `rdo`, `stream` (13 cases).  The
same script then generates the five-frame 64x64 I444 baseline, runs the
fixed legacy configuration and checks the roundtrip and the byte-for-byte
comparison against `task_support/legacy.bit` and `task_support/legacy.yuv`.

The `stream` group itself generates a five-frame 64x64 I444 video with
repeating multicolor panes and a few out-of-table speck pixels, drives the
real `Thorenc`/`Thordec` entry points in-process, asserts palette is selected
naturally (observed 31 committed 8x8 palette blocks across the sequence at
QP 26), compares every frame and every Y/U/V plane between the encoder
reconstruction and decoder output, and runs an additional
deblocking+CLPF example through the built binaries.  It also checks that
`-palette 0` still round-trips the new content in legacy format and that
unsupported palette combinations and unknown container versions fail
nonzero.
