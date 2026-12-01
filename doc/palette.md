# Thor palette mode (`-palette 1`)

This document specifies the palette-coded block mode added for 8-bit 4:4:4
streams. It describes the bit syntax, the per-picture colour cache and its
transaction rules, and gives a self-contained hexadecimal example that a
reader can parse without the codec.

Everything in this document applies only when the encoder is run with
`-palette 1`. With `-palette 0` (the default) no extension prefix is written
and the bitstream is byte-for-byte the previous format.

## 1. Scope and constraints

The mode is allowed only for:

* 8-bit input, internal and frame bit depth (I444, no high bit-depth),
* I and P pictures (`num_reorder_pics=0`), no interpolated reference
  (`interp_ref=0`),
* CDEF disabled (`-cdef 0`).

Any other combination is rejected by `check_parameters()` before the input or
output files are opened.

Palette mode codes complete leaf blocks of size 8, 16 or 32 only. A block is
"complete" when its whole extent lies inside the picture. At 8, 16 or 32 the
fourth (8x8) child of a split is still coded normally, because the smallest
palette block is also 8x8; only the parent's own mode is replaced.

The mode is lossless before in-loop filtering: each pixel is a Y/U/V triple
and either an index into the block table or an escape that carries the
original triple. Palette blocks therefore always reproduce the source exactly.
That does not mean the encoder always prefers them: the rate-distortion
comparison uses the true reconstruction, and the ordinary skip/merge/inter/
intra candidates keep competing.

## 2. Stream syntax change

When the feature is enabled, the first packet payload begins with a six-byte
extension prefix before the original sequence header:

```
00 00 54 50 01 01
 ^^^^^ ^^^^^ ^^ ^^
 |     |     |  feature byte: bit 0 = palette enabled, other bits must be 0
 |     |     version (1)
 |     ASCII "TP"
 two zero bytes
```

The two leading zero bytes cannot occur in the old format: they would encode a
picture width of zero, which is illegal. The decoder therefore recognises the
prefix with a 16-bit look-ahead and otherwise parses the old sequence header
unchanged. The decoder rejects an unknown tag, a version other than 1, or any
feature bit other than the palette bit. The outer container is unchanged: the
four-byte big-endian packet length still counts every following byte of the
packet, including the prefix and the original sequence header.

The palette flag in the sequence header enables the per-leaf palette flag
described below for every frame. The mode is not signalled per frame.

## 3. Per-leaf syntax

For every codeable leaf the existing split / super-mode syntax comes first,
exactly as before. After that, when the sequence header has the palette bit
set and the leaf is complete with size 8, 16 or 32, one bit follows:

```
palette_flag:     1 bit
    0  -> the ordinary mode selected by the super-mode syntax is used
    1  -> this is a palette leaf; its mode is palette
```

If the flag is 1 the palette payload immediately follows. If it is 0 the rest
of the block is the ordinary syntax, byte-identical to the non-palette mode
(so with the feature on, an ordinary leaf simply costs one extra zero bit).
Palette leaves carry no intra mode, no motion vectors and no residual.
For deblocking they are classified as intra blocks; no motion vector is stored
for them in the inter candidate arrays.

The payload is:

```
palette_payload:  K_minus_1:              3 bits (K = K_minus_1 + 1, 1..8)
                  table_entry[K]:         variable, see below, in table order
                  index_map[size*size]:   variable, raster order inside the block
```

The index map is in block raster order: row by row from top to bottom, and
left to right inside each row.

### 3.1 Table construction (encoder)

The encoder counts the Y/U/V triples of the source block. The candidates are
the eight most frequent triples, or all distinct triples if there are fewer
than eight. They are ordered by descending occurrence count; ties are broken by
ascending Y/U/V lexicographic order (compare Y, then U, then V as unsigned
bytes). The resulting table is `entry[0..K-1]`, with `1 <= K <= 8`, and no two
entries may be equal.

Entries whose triple is not in the table are coded as escapes.

### 3.2 Table entries and the colour cache

A per-picture cache of up to 16 colour triples is maintained. It is cleared at
the start of every picture. A palette leaf codes each of its `K` table entries,
in table order, relative to the cache as it stood at the start of that block:

```
table_entry:      1 bit  use_cache
    use_cache = 0:  24 bits = Y<<16 | U<<8 | V   (literal triple)
    use_cache = 1:   4 bits = cache position 0..15 (0 is most recent)
```

A cache position is only valid if it is less than the current cache length.
Decoding a whole table does not change the cache: the cache is only updated
after the complete block has been parsed and validated (see section 4). Cache
entries referenced by position must be used exactly as stored; the decoder
rejects a cache position that is out of range, just as it rejects duplicate
table entries.

### 3.3 Index map

Let `bits = ceil(log2(K + 1))`, the width of an explicit index. For `K = 1`
this is 1 bit, for `K = 2` 2 bits, up to `K = 8` at 4 bits.

The prediction for pixel `(x, y)` depends on already-decoded neighbours of the
same block:

1. if the pixel has a left neighbour in the block, and that neighbour's
   decoded index is not an escape, use that index;
2. otherwise, if it has an above neighbour in the block, and that neighbour's
   decoded index is not an escape, use that index;
3. otherwise use index 0.

Because the prediction is only taken from non-escape indices, an escape never
acts as a predictor for the pixel to its right or below.

```
index_map pixel:
    0                        : pixel index == prediction (one bit total)
    1  + bits  index_value   : explicit index
        index_value <  K     : table index, pixel = entry[index_value]
        index_value == K     : escape, followed by 24 bits Y<<16|U<<8|V of the
                               original triple
```

`index_value` can never exceed `K` (no other values are possible in `bits`
bits below `2^bits`; the encoder never emits one, and a decoder that sees a
value greater than `K` must reject the block). An escape's colour is not
inserted into the table and does not change `K`.

### 3.4 Cache update (transaction boundary)

After the whole palette payload has been parsed successfully, the block's
table is committed to the cache:

1. take the block's `K` triples in table order;
2. drop duplicates within that ordered list;
3. append the previous cache's entries in their existing order, dropping any
   triple already present;
4. keep only the first 16 entries.

So the newest table's entries occupy the front of the cache, in table order,
followed by the older entries. An ordinary (non-palette) leaf does not change
the cache at all.

The commit is atomic: a block whose syntax fails (truncation, invalid cache
position, duplicate entry, out-of-range index) changes nothing, and decoding
of the picture stops with a non-zero error. The encoder applies the same rule
to its search: the cache state visible to a leaf is the result of the leaves
that were actually selected along the committed quadtree, never of leaves that
were merely tried. In particular, when a large block is compared against its
split, the split's leaf commits are staged; if the large block wins they are
discarded, and the next block sees exactly the cache the large block started
from. Within one staged split, a leaf that is selected before a later sibling
is visible to that sibling.

The decoder and encoder therefore walk the same sequence of committed leaves,
in the same order, and end each picture with the same cache.

## 4. Decoder behaviour

The decoder parses the palette flag after the super-mode syntax for complete
leaves of size 8, 16 or 32 whenever the sequence header's palette bit is set.
A palette leaf is reconstructed directly from the table and index map; it is
stored in the reconstruction picture and participates in deblocking (as an
intra block) and CLPF like any other block. Later P pictures reference the
filtered reconstruction through the normal reference picture path.

Any of the following makes the palette payload invalid and stops the picture
with a non-zero exit status:

* truncation of the K field, a table entry, an index bit or an escape triple,
* a cache position greater than or equal to the current cache length,
* two equal triples in the table,
* an explicit index value greater than K.

## 5. Worked hexadecimal example

This is a single 8x8 palette leaf with `K = 1` and no escapes, so every pixel
is predicted from its left neighbour after the first. The colour cache is
empty (picture start), so the table entry is a literal triple.

Bit string (92 bits total), most significant bit first:

```
K_minus_1 = 0                 -> 000
entry[0] literal              -> 0
entry[0] Y<<16|U<<8|V         -> 00000000 00000001 00000010 00000011  (1,2,3)
index map                     -> 0  (pixel 0 matches its default prediction 0)
                                 0  (63 more zero bits)
```

The index map is 64 bits here because K=1 and every pixel matches the
prediction. Grouping the 92 bits, MSB first, into bytes:

```
00000000 00010000 00100000 00110000 00000000 00000000
00000000 00000000 00000000 00000000 00000000 0000
```

As hex (the first 92 bits occupy 12 bytes; the final 4 bits are unused
padding):

```
00 10 20 30 00 00 00 00 00 00 00 00
```


To parse it by hand: read 3 bits (`000` -> K=1), then 1 bit (`0` -> literal),
then the 24-bit triple (bits 4..27), which spans the rest of byte 0 and all of
bytes 1 and 2 and the high nibble of byte 3:

```
00 10 20 30  ->  bits 0..3: 0000 (K-1 = 000, hit = 0)
                 bits 4..27: 0001 0000 0010 0000 0011 0000 = 0x010203
                 -> Y = 1, U = 2, V = 3
```

The index map starts at bit 28, the low nibble of byte 3. It contains 64 zero
bits (one per pixel: each matches its prediction), so bytes 4..11 are zero and
the last nibble is unused. After 92 bits the block is complete and every pixel
is (1,2,3). The cache then contains the single triple `(1,2,3)`.

The exact byte string above is decoded by `tests/palette_checks.c` (syntax
group) with the production parser and compared pixel for pixel against the
reference decoder.

## 6. Parameter summary

| option | default | meaning |
| --- | --- | --- |
| `-palette` | `0` | 0 disables the mode and reproduces the old bitstream; 1 enables the palette leaf mode, the extension prefix and the palette flag. |
