# ProRes 4444 with 16-bit alpha

JCodec's ProRes encoder now supports progressive 4:4:4 frames carrying a
separate, lossless 16-bit alpha channel, and the decoder can restore both the
four real chroma quadrants and the alpha plane. The existing 4:2:2 entry points
are unchanged.

## Encoding

```java
ProresEncoder encoder = new ProresEncoder(ProresEncoder.Profile.HQ, false);
ByteBuffer output = ByteBuffer.allocate(width * height * 24 + 4096);

Picture picture = Picture.createCroppedHiBD(width, height, 2,
        ColorSpace.YUV444, new Rect(0, 0, width, height));
// high bytes are stored 128-shifted, low bits carry the two extra 10-bit bits
short[] alpha16 = new short[width * height];

ProresEncoder.EncodedFrame frame =
        encoder.encodeFrameWithAlpha(picture, alpha16, output);
ByteBuffer data = frame.getData();
```

Input requirements:

* The encoder must be progressive (`new ProresEncoder(profile, false)`).
* The picture must be `ColorSpace.YUV444` with Y, U and V planes; when the
  picture is high bit depth, low-bit planes are read as well.
* `alpha16` is laid out row by row using the picture storage width and is
  interpreted as unsigned 0..65535.
* The alpha array and the picture planes are not modified.

The produced frame is a normal `icpf` frame with:

* `chroma_type = 3` (4:4:4),
* `alpha_info = 2` (16-bit alpha),
* stream version 1,
* an 8-byte slice header with explicit Y, U and V lengths followed by the
  alpha bytes.

Colour is still transformed with the existing 10-bit DCT and the profile's
HQ/other quantization matrices. Alpha is not DCT transformed and never goes
through an RGB conversion or premultiplication. Each macroblock's three colour
planes each carry four 8x8 blocks; the chroma blocks are serialized in ProRes
TL, BL, TR, BR order.

Slices are still at most 8 macroblocks wide, with shorter tail slices on the
right, one macroblock row per picture row. Right and bottom edges beyond the
visible size replicate the nearest valid pixel (and alpha sample); the padding
is only used for coding and is excluded by the display rectangle.

## Decoding

```java
byte[][] high = new byte[][] { new byte[codedW * codedH], ... };
byte[][] low  = new byte[][] { new byte[codedW * codedH], ... }; // nullable
short[] alpha16 = new short[codedW * codedH];

Picture picture = new ProresDecoder().decodeFrameWithAlpha(
        ByteBuffer.wrap(frameBytes), high, low, alpha16);
```

`decodeFrameWithAlpha` returns a picture with the same colour space, storage
size and crop convention as `decodeFrameHiBD`, but 4:4:4 chroma is placed in
its real TL, BL, TR, BR positions. Alpha is written using the storage width of
the returned picture:

* 8-bit alpha (`alpha_info = 1`) samples are expanded by multiplying by 257,
* 16-bit alpha (`alpha_info = 2`) samples are returned as-is,
* frames without alpha (ordinary 4:2:2 or 4:4:4) are filled with 65535.

Each slice's alpha rectangle is decoded independently with a predictor that
starts at 65535 and is then written into the picture, so padding columns never
spill into the next row and a predictor never carries across slices.

Malformed input fails with `IllegalArgumentException`: missing/short planes,
corrupt or non-closing length fields, a truncated alpha bitstream, or a run
that exceeds the slice rectangle. Interlaced frames are rejected by this entry
point; the legacy `decodeFrame`/`decodeFrameHiBD` interlaced behaviour is
unchanged.

## Alpha wire format

Alpha samples are scanned in raster order over the whole slice rectangle. For
each slice the predictor starts at `65535` (`(1 << depth) - 1`).

* The first sample is always a differential value.
* A delta starts with one bit: `1` selects the long form (a full `depth`-bit
  two's-complement delta), `0` selects the short form (`7` bits for 16-bit
  alpha, `4` bits for 8-bit alpha). In the short form the low bit is the sign
  and the magnitude is `(code + 2) >> 1`.
* Deltas are added modulo `1 << depth`.
* After a change, a control bit picks the next item: `1` starts another delta,
  `0` starts a run. A run carries a 4-bit count; a zero count then reads 11
  more bits. The count excludes the already-emitted sample and is followed by
  a delta. A run that would exceed the slice rectangle is an error.
* Trailing control bits after the sample count is satisfied are allowed.

## Example and tests

Run the bundled example and self-check (from the repository root):

```bash
bash task_support/run.sh target
```

This compiles the tree, runs the 4:2:2 baseline, the `color`/`alpha`/`boundaries`
test groups, then the round-trip example and its independent verifier.

`Prores4444RoundTrip` builds a 130x33 10-bit YUV444 picture with arbitrary
16-bit alpha and writes:

```bash
java -cp .task-build/classes Prores4444RoundTrip out.prores out.alpha16le
```

The `.prores` file is a complete icpf frame; `.alpha16le` holds the visible
alpha plane as little-endian unsigned 16-bit samples. The test class can verify
that pair independently:

```bash
java -cp .task-build/classes org.jcodec.codecs.prores.Prores4444Test out.prores out.alpha16le
```

`Prores4444Test`'s `color`, `alpha` and `boundaries` groups are public static
and use `task_support.Check`. They decode the external `quad-color.prores` and
`normal.prores` fixtures against their independently supplied plane/alpha data,
exercise 18x17, 130x33 and 160x32 frames, verify slice bookkeeping and slice
isolation, reject corrupt input, and confirm that the legacy 4:2:2 paths are
unchanged. No FFmpeg binary or external dependency is required.
