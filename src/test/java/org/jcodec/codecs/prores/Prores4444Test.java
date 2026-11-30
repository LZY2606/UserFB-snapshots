package org.jcodec.codecs.prores;

import static task_support.Check.check;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.nio.ByteBuffer;

import org.jcodec.common.io.BitReader;
import org.jcodec.common.io.BitWriter;
import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.PictureHiBD;

/**
 * ProRes 4444 progressive encode/decode tests.
 *
 * The three groups are driven by task_support.Runner and record every
 * assertion through task_support.Check. The class also has a main entry that
 * independently verifies the files produced by samples/Prores4444RoundTrip.
 */
public class Prores4444Test {

    private static final String FIXTURE_DIR = "task_support/fixtures";

    // Expected pattern of samples/Prores4444RoundTrip, defined independently
    // here so the sample output is checked against the specification rather
    // than against the sample's own constants.
    private static final int SAMPLE_WIDTH = 130;
    private static final int SAMPLE_HEIGHT = 33;

    private static int sampleY(int x, int y) {
        return 64 + ((x * 7 + y * 11) % 900);
    }

    private static int sampleU(int x, int y) {
        return 256 + ((x * 13 + y * 5) % 600);
    }

    private static int sampleV(int x, int y) {
        return 256 + ((x * 17 + y * 3) % 600);
    }

    private static int sampleAlpha(int x, int y) {
        if (x == 0)
            return (y & 1) == 0 ? 0 : 65535;
        if (y == 10 && x >= 5 && x <= 19)
            return 50000;
        if (y == 11 && x >= 5 && x <= 20)
            return 50001;
        if (y == SAMPLE_HEIGHT - 1 && x >= SAMPLE_WIDTH - 17)
            return 4242;
        return (x * 49993 + y * 6497 + 17) & 0xffff;
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 2)
            throw new IllegalArgumentException("usage: Prores4444Test <frame.prores> <visible.alpha16le>");
        verifySampleOutput(new File(args[0]), new File(args[1]));
        System.out.println("PRORES4444_SAMPLE_OK");
    }

    // ------------------------------------------------------------------ color

    public static void color() throws Exception {
        verifyExternalQuadFrame();
        verifySelfEncodedChroma();
    }

    private static void verifyExternalQuadFrame() throws Exception {
        byte[] frame = readFile(new File(FIXTURE_DIR, "quad-color.prores"));
        byte[] raw = readFile(new File(FIXTURE_DIR, "quad-color.yuv444p10le"));

        int w = 16, h = 16;
        byte[][] target = planes(w * h);
        byte[][] lowBits = planes(w * h);
        short[] alpha = new short[w * h];

        Picture pic = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), target, lowBits, alpha);
        check(pic.getColor() == ColorSpace.YUV444, "external frame must decode as YUV444");
        check(pic.getWidth() == w && pic.getHeight() == h, "external storage size");
        check(pic.getCroppedWidth() == w && pic.getCroppedHeight() == h, "external crop size");

        int[][] expected = new int[3][w * h];
        for (int plane = 0; plane < 3; plane++)
            for (int i = 0; i < w * h; i++)
                expected[plane][i] = le16(raw, plane * w * h + i);

        int maxError = 0;
        for (int plane = 0; plane < 3; plane++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int i = y * w + x;
                    int got = tenBit(target[plane][i], lowBits[plane][i]);
                    maxError = Math.max(maxError, Math.abs(got - expected[plane][i]));
                }
        check(maxError <= 20, "external quad frame per-pixel error, got " + maxError);

        // The raw fixture is built from the source pattern, not from our
        // decoder: quadrants must land at their real raster positions.
        int[][] uQuad = { { 200, 400 }, { 600, 800 } };
        int[][] vQuad = { { 250, 450 }, { 650, 850 } };
        for (int qy = 0; qy < 2; qy++)
            for (int qx = 0; qx < 2; qx++) {
                int x = qx * 8 + 4;
                int y = qy * 8 + 4;
                int i = y * w + x;
                int u = tenBit(target[1][i], lowBits[1][i]);
                int v = tenBit(target[2][i], lowBits[2][i]);
                check(Math.abs(u - uQuad[qy][qx]) <= 20, "U quadrant " + qy + "," + qx + " got " + u);
                check(Math.abs(v - vQuad[qy][qx]) <= 20, "V quadrant " + qy + "," + qx + " got " + v);
            }

        // No-alpha 4:4:4 frame must report a fully opaque plane.
        for (int i = 0; i < alpha.length; i++)
            check((alpha[i] & 0xffff) == 65535, "external no-alpha frame must be opaque");
    }

    private static void verifySelfEncodedChroma() {
        // Non-macroblock-sized frame with full-resolution chroma and varying
        // low bits; every 8x8 chroma block carries different content so a
        // TL/TR/BL/BR swap would immediately exceed the tolerance.
        int w = 18, h = 17;
        int n = w * h;
        int[][] samples = new int[3][n];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                samples[0][i] = 100 + ((x * 13 + y * 7) % 850);
                samples[1][i] = 64 + ((x * 29 + y * 3) % 900);
                samples[2][i] = 64 + ((x * 3 + y * 31) % 900);
            }
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        short[] alpha = new short[n];
        for (int i = 0; i < n; i++)
            alpha[i] = (short) ((i * 131 + 7) & 0xffff);

        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                ByteBuffer.allocate(n * 32 + 4096)).getData();

        int cw = (w + 15) & ~15;
        int ch = (h + 15) & ~15;
        byte[][] target = planes(cw * ch);
        byte[][] lowBits = planes(cw * ch);
        short[] decodedAlpha = new short[cw * ch];
        Picture out = new ProresDecoder().decodeFrameWithAlpha(data.duplicate(), target, lowBits, decodedAlpha);

        check(out.getColor() == ColorSpace.YUV444, "self frame colorspace");
        check(out.getWidth() == cw && out.getHeight() == ch, "self storage size");
        check(out.getCroppedWidth() == w && out.getCroppedHeight() == h, "self crop size");

        int maxError = 0;
        int variedLowBits = 0;
        for (int plane = 0; plane < 3; plane++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int i = y * cw + x;
                    byte lo = lowBits[plane][i];
                    if (lo != 0)
                        variedLowBits++;
                    int got = tenBit(target[plane][i], lo);
                    maxError = Math.max(maxError, Math.abs(got - samples[plane][y * w + x]));
                }
        check(maxError <= 20, "self chroma per-pixel error " + maxError);
        check(variedLowBits > 0, "low two bits must actually be exercised");

        // Right and bottom padding replicate the nearest valid pixel, for the
        // high bytes, the low bits and the alpha plane alike. Color goes
        // through the lossy DCT, so padding is compared within the same
        // tolerance as real samples; alpha stays lossless and exact.
        for (int y = 0; y < ch; y++) {
            for (int x = w; x < cw; x++) {
                int i = y * cw + x;
                int ref = y * cw + (w - 1);
                for (int plane = 0; plane < 3; plane++)
                    check(Math.abs(tenBit(target[plane][i], lowBits[plane][i])
                            - tenBit(target[plane][ref], lowBits[plane][ref])) <= 24,
                            "right fill replicates last column plane " + plane);
                check(decodedAlpha[i] == decodedAlpha[ref], "right fill alpha");
            }
        }
        for (int y = h; y < ch; y++) {
            for (int x = 0; x < cw; x++) {
                int i = y * cw + x;
                int srcX = Math.min(x, w - 1);
                int ref = (h - 1) * cw + srcX;
                for (int plane = 0; plane < 3; plane++)
                    check(Math.abs(tenBit(target[plane][i], lowBits[plane][i])
                            - tenBit(target[plane][ref], lowBits[plane][ref])) <= 24,
                            "bottom fill replicates last row plane " + plane);
                check(decodedAlpha[i] == decodedAlpha[ref], "bottom fill alpha");
            }
        }

        // Explicit 16x16 quadrant pattern through our own encoder as a second
        // full-resolution chroma block layout.
        verifySelfQuadFrame();
    }

    private static void verifySelfQuadFrame() {
        int w = 16, h = 16;
        int[][] samples = new int[3][w * h];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                int qx = x >> 3;
                int qy = y >> 3;
                samples[0][i] = 512;
                samples[1][i] = 210 + qx * 110 + qy * 220;
                samples[2][i] = 260 + qx * 120 + qy * 240;
            }
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        short[] alpha = new short[w * h];
        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                ByteBuffer.allocate(w * h * 32)).getData();
        byte[][] target = planes(w * h);
        byte[][] lowBits = planes(w * h);
        new ProresDecoder().decodeFrameWithAlpha(data, target, lowBits, new short[w * h]);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                check(Math.abs(tenBit(target[1][i], lowBits[1][i]) - samples[1][i]) <= 20, "self U quadrant at " + x
                        + "," + y);
                check(Math.abs(tenBit(target[2][i], lowBits[2][i]) - samples[2][i]) <= 20, "self V quadrant at " + x
                        + "," + y);
            }
    }

    // ------------------------------------------------------------------ alpha

    public static void alpha() throws Exception {
        verifyExternalAlpha();
        verifyEncodedAlphaPatterns();
        verifyIndependentAlphaCodewords();
    }

    private static void verifyExternalAlpha() throws Exception {
        byte[] frame = readFile(new File(FIXTURE_DIR, "normal.prores"));
        byte[] raw = readFile(new File(FIXTURE_DIR, "normal.alpha16le"));
        int w = 160, h = 32;
        check(raw.length == w * h * 2, "external raw alpha size");

        byte[][] target = planes(w * h);
        byte[][] lowBits = planes(w * h);
        short[] alpha = new short[w * h];
        Picture pic = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), target, lowBits, alpha);
        check(pic.getColor() == ColorSpace.YUV444, "external alpha frame colorspace");

        int mismatches = 0;
        for (int i = 0; i < w * h; i++)
            if ((alpha[i] & 0xffff) != le16(raw, i))
                mismatches++;
        check(mismatches == 0, "external alpha must match sample-for-sample, mismatches " + mismatches);
    }

    private static void verifyEncodedAlphaPatterns() {
        // Edge values, alternating deltas and explicit 15/16 runs.
        int w = 160, h = 16;
        int n = w * h;
        short[] alpha = new short[n];
        int[] edge = { 0, 65535, 1, 65534 };
        for (int i = 0; i < n; i++) {
            int x = i % w;
            int y = i / w;
            if (i < edge.length)
                alpha[i] = (short) edge[i];
            else if (x >= 20 && x < 35)
                alpha[i] = (short) (y % 2 == 0 ? 7 : 65529); // alternating short deltas
            else if (y == 4 && x >= 40 && x < 55)
                alpha[i] = (short) 30000; // exactly 15 repeats
            else if (y == 5 && x >= 40 && x < 56)
                alpha[i] = (short) 30001; // exactly 16 repeats
            else
                alpha[i] = (short) ((i * 4099 + 13) & 0xffff);
        }
        assertAlphaRoundTrip(w, h, alpha, "patterns");

        // End-of-slice maximum run: a 128x16 slice holds 2048 samples, so the
        // run after the first sample is 2047, the largest run of that slice.
        {
            int sw = 128, sh = 16;
            short[] a = new short[sw * sh];
            a[0] = 7;
            for (int i = 1; i < a.length; i++)
                a[i] = (short) 9;
            assertAlphaRoundTrip(sw, sh, a, "max slice run");
        }

        // Tail slice (32x16 = 512 samples) fully constant after its first
        // sample while the leading slice differs: exercises slice isolation.
        {
            int sw = 160, sh = 16;
            short[] a = new short[sw * sh];
            for (int y = 0; y < sh; y++)
                for (int x = 0; x < sw; x++)
                    a[y * sw + x] = (short) (x < 128 ? 100 : 200);
            short[] got = assertAlphaRoundTrip(sw, sh, a, "tail slice constant");
            check((got[128] & 0xffff) == 200, "tail slice predictor must restart per slice");
        }
    }

    private static short[] assertAlphaRoundTrip(int w, int h, short[] alpha, String label) {
        int n = w * h;
        int[][] samples = new int[3][n];
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                ByteBuffer.allocate(n * 32 + 4096)).getData();
        int cw = (w + 15) & ~15;
        int ch = (h + 15) & ~15;
        short[] decoded = new short[cw * ch];
        new ProresDecoder().decodeFrameWithAlpha(data, planes(cw * ch), planes(cw * ch), decoded);
        int mismatches = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if ((decoded[y * cw + x] & 0xffff) != (alpha[y * w + x] & 0xffff))
                    mismatches++;
        check(mismatches == 0, label + " alpha round trip mismatches " + mismatches);
        return decoded;
    }

    private static void verifyIndependentAlphaCodewords() {
        // Literal bitstream, built without the encoder, for 16-bit alpha.
        // prev starts at 65535:
        // long diff 2 -> 1; run 3; long diff 65533 -> 65534; run 2; long
        // diff 302 -> 300.
        BitWriter bw = new BitWriter(ByteBuffer.allocate(64));
        bw.write1Bit(1);
        bw.writeNBit(2, 16);
        bw.write1Bit(0);
        bw.writeNBit(3, 4);
        bw.write1Bit(1);
        bw.writeNBit(65533, 16);
        bw.write1Bit(0);
        bw.writeNBit(2, 4);
        bw.write1Bit(1);
        bw.writeNBit(302, 16);
        bw.flush();
        short[] dst = new short[8];
        decodeAlpha(bw, 16, dst);
        int[] expected = { 1, 1, 1, 1, 65534, 65534, 65534, 300 };
        for (int i = 0; i < expected.length; i++)
            check((dst[i] & 0xffff) == expected[i], "literal long-diff/run sample " + i);

        // Short positive and negative deltas: +1, -1, +64, -64.
        BitWriter shorts = new BitWriter(ByteBuffer.allocate(64));
        shorts.write1Bit(0);
        shorts.writeNBit(0, 7);
        shorts.write1Bit(1);
        shorts.write1Bit(0);
        shorts.writeNBit(1, 7);
        shorts.write1Bit(1);
        shorts.write1Bit(0);
        shorts.writeNBit(126, 7);
        shorts.write1Bit(1);
        shorts.write1Bit(0);
        shorts.writeNBit(127, 7);
        shorts.flush();
        short[] sd = new short[4];
        decodeAlpha(shorts, 16, sd);
        int[] se = { 0, 65535, 63, 65535 };
        for (int i = 0; i < se.length; i++)
            check((sd[i] & 0xffff) == se[i], "literal short-diff sample " + i);

        // 8-bit alpha expands through multiplication by 257.
        BitWriter eight = new BitWriter(ByteBuffer.allocate(32));
        eight.write1Bit(0);
        eight.writeNBit(0, 4); // +1 -> 0
        eight.write1Bit(0);
        eight.writeNBit(2, 4); // run 2
        eight.write1Bit(1);
        eight.writeNBit(200, 8); // diff 200
        eight.flush();
        short[] ed = new short[4];
        decodeAlpha(eight, 8, ed);
        int[] ee = { 0, 0, 0, 200 * 257 };
        for (int i = 0; i < ee.length; i++)
            check((ed[i] & 0xffff) == ee[i], "8-bit alpha expansion sample " + i + " got " + (ed[i] & 0xffff));

        // Run exceeding the slice rectangle must fail.
        BitWriter overrun = new BitWriter(ByteBuffer.allocate(32));
        overrun.write1Bit(1);
        overrun.writeNBit(5, 16);
        overrun.write1Bit(0);
        overrun.writeNBit(7, 4);
        overrun.flush();
        expectAlphaFailure(overrun, new short[3], 16, "alpha run over rectangle");

        // Truncated alpha bitstream must fail.
        BitWriter truncated = new BitWriter(ByteBuffer.allocate(32));
        truncated.write1Bit(1);
        truncated.writeNBit(5, 16);
        truncated.write1Bit(1); // promises another 16-bit delta that never comes
        truncated.flush();
        expectAlphaFailure(truncated, new short[8], 16, "truncated alpha bitstream");

        // Encoder literal check: first sample 0 after prev 65535 is the +1
        // short delta (flag 0, 7-bit code 0); the repeated second sample is a
        // run of one.
        BitWriter enc = new BitWriter(ByteBuffer.allocate(64));
        ProresEncoder.encodeAlphaPlane(enc, new short[] { 0, 0 }, 16);
        enc.flush();
        enc.getBuffer().flip();
        BitReader reader = BitReader.createBitReader(enc.getBuffer());
        check(reader.read1Bit() == 0, "encoder emits short-diff flag for +1");
        check(reader.readNBit(7) == 0, "encoder short code for +1 is zero");
        check(reader.read1Bit() == 0, "repeated sample starts a run");
        check(reader.readNBit(4) == 1, "run length excludes the emitted sample");

        // A 16-bit-domain wrap that does not fit the short form stays literal.
        BitWriter wrapped = new BitWriter(ByteBuffer.allocate(64));
        ProresEncoder.encodeAlphaPlane(wrapped, new short[] { (short) (65535 - 100) }, 16);
        wrapped.flush();
        wrapped.getBuffer().flip();
        BitReader wrapReader = BitReader.createBitReader(wrapped.getBuffer());
        check(wrapReader.read1Bit() == 1, "large wrapped delta uses the long form");
        check(wrapReader.readNBit(16) == (65536 - 100), "long delta wraps in the 16-bit domain");

        // Encoder picks the 11-bit run form for a run of 16 and the nibble
        // form for a run of 15.
        check(emitsExtendedRun(16), "encoder uses 11-bit run for length 16");
        check(!emitsExtendedRun(15), "encoder uses nibble run for length 15");
    }

    private static boolean emitsExtendedRun(int run) {
        short[] rect = new short[run + 2];
        rect[0] = 100;
        for (int i = 1; i < rect.length; i++)
            rect[i] = 200;
        BitWriter bw = new BitWriter(ByteBuffer.allocate(128));
        ProresEncoder.encodeAlphaPlane(bw, rect, 16);
        bw.flush();
        bw.getBuffer().flip();
        BitReader bits = BitReader.createBitReader(bw.getBuffer());
        // First two values both exceed the short-diff range: skip two long
        // deltas, the second one is followed by the run control bit.
        bits.read1Bit();
        bits.readNBit(16);
        bits.read1Bit();
        bits.readNBit(16);
        check(bits.read1Bit() == 0, "run control introduces the repeated value");
        return bits.readNBit(4) == 0;
    }

    private static void decodeAlpha(BitWriter writer, int depth, short[] dst) {
        ByteBuffer bb = writer.getBuffer();
        bb.flip();
        int regionBits = bb.remaining() * 8;
        ProresDecoder.decodeSliceAlpha(BitReader.createBitReader(bb), depth, dst, regionBits);
    }

    private static void expectAlphaFailure(BitWriter writer, short[] dst, int depth, String message) {
        ByteBuffer bb = writer.getBuffer();
        bb.flip();
        int regionBits = bb.remaining() * 8;
        boolean threw = false;
        try {
            ProresDecoder.decodeSliceAlpha(BitReader.createBitReader(bb), depth, dst, regionBits);
        } catch (IllegalArgumentException e) {
            threw = true;
        }
        check(threw, message);
    }

    // -------------------------------------------------------------- boundaries

    public static void boundaries() throws Exception {
        verifyRequiredDimensions();
        verifySliceLedger();
        verifySliceIsolationAndRowWrap();
        verifyRejectedInputs();
        verifyLegacy422();
    }

    private static void verifyRequiredDimensions() {
        int[][] dims = { { 18, 17 }, { 130, 33 }, { 160, 32 } };
        for (int[] dim : dims) {
            int w = dim[0], h = dim[1], n = w * h;
            int[][] samples = new int[3][n];
            short[] alpha = new short[n];
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int i = y * w + x;
                    samples[0][i] = 64 + ((x * 7 + y * 11) % 900);
                    samples[1][i] = 64 + ((x * 13 + y * 5) % 900);
                    samples[2][i] = 64 + ((x * 17 + y * 3) % 900);
                    alpha[i] = (short) ((x * 49993 + y * 6497 + 17) & 0xffff);
                }
            Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples,
                    ColorSpace.YUV444, 10));
            ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                    ByteBuffer.allocate(n * 32 + 4096)).getData();
            int cw = (w + 15) & ~15;
            int ch = (h + 15) & ~15;
            byte[][] target = planes(cw * ch);
            byte[][] lowBits = planes(cw * ch);
            short[] decodedAlpha = new short[cw * ch];
            Picture out = new ProresDecoder().decodeFrameWithAlpha(data, target, lowBits, decodedAlpha);
            check(out.getCroppedWidth() == w && out.getCroppedHeight() == h, "required dimension crop " + w + "x" + h);
            int maxError = 0;
            int alphaMismatches = 0;
            for (int plane = 0; plane < 3; plane++)
                for (int y = 0; y < h; y++)
                    for (int x = 0; x < w; x++) {
                        int i = y * cw + x;
                        maxError = Math.max(maxError,
                                Math.abs(tenBit(target[plane][i], lowBits[plane][i]) - samples[plane][y * w + x]));
                    }
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    if ((decodedAlpha[y * cw + x] & 0xffff) != (alpha[y * w + x] & 0xffff))
                        alphaMismatches++;
            check(maxError <= 20, "required dimension color error " + w + "x" + h + " = " + maxError);
            check(alphaMismatches == 0, "required dimension alpha " + w + "x" + h);
        }
    }

    private static void verifySliceLedger() throws Exception {
        int w = 130, h = 33;
        int n = w * h;
        int[][] samples = new int[3][n];
        for (int i = 0; i < n; i++)
            samples[0][i] = samples[1][i] = samples[2][i] = 128 + (i % 800);
        short[] alpha = new short[n];
        for (int i = 0; i < n; i++)
            alpha[i] = (short) ((i * 131) & 0xffff);
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                ByteBuffer.allocate(n * 32 + 4096)).getData();
        byte[] frame = new byte[data.remaining()];
        data.duplicate().get(frame);

        check(((frame[0] & 0xff) << 24 | (frame[1] & 0xff) << 16 | (frame[2] & 0xff) << 8 | frame[3] & 0xff) == frame.length,
                "frame size field closes over the whole icpf frame");
        check(frame[4] == 'i' && frame[5] == 'c' && frame[6] == 'p' && frame[7] == 'f', "icpf signature");
        check(u16(frame, 8) == 148, "frame header size");
        check((frame[10] & 0xff) == 0 && (frame[11] & 0xff) == 1, "format version 1");
        int flags1 = frame[20] & 0xff;
        check(((flags1 >> 6) & 3) == 3, "chroma_type 3");
        check(((flags1 >> 2) & 3) == 0, "progressive frame type");
        check((frame[25] & 0xf) == 2, "alpha_info 2");

        int mbWidth = (w + 15) >> 4;
        int mbHeight = (h + 15) >> 4;
        int expectedSlices = expectedSliceCount(mbWidth, mbHeight);
        int phPos = 148 + 8;
        int pictureHeaderSize = (frame[phPos] & 0xff) >> 3;
        check(pictureHeaderSize == 8, "picture header size");
        int sliceCount = ((frame[phPos + 5] & 0xff) << 8) | (frame[phPos + 6] & 0xff);
        check(sliceCount == expectedSlices, "slice table count " + sliceCount + " vs " + expectedSlices);
        int log2SliceMbWidth = frame[phPos + 7] & 0xff;
        check(log2SliceMbWidth == 3 << 4, "default slice width is eight macroblocks");

        int tablePos = phPos + pictureHeaderSize;
        int p = tablePos + (sliceCount << 1);
        int fullSlices = 0;
        int tailSlices = 0;
        for (int i = 0; i < sliceCount; i++) {
            int sliceSize = ((frame[tablePos + 2 * i] & 0xff) << 8) | (frame[tablePos + 2 * i + 1] & 0xff);
            int start = p;
            int sliceHdrSize = (frame[p] & 0xff) >> 3;
            check(sliceHdrSize == 8, "alpha slice carries explicit Y/U/V lengths");
            int ySize = u16(frame, p + 2);
            int uSize = u16(frame, p + 4);
            int vSize = u16(frame, p + 6);
            check(ySize > 0 && uSize > 0 && vSize > 0, "color plane lengths are present");
            int alphaBytes = sliceSize - sliceHdrSize - ySize - uSize - vSize;
            check(alphaBytes > 0, "slice retains an alpha region");
            check(sliceHdrSize + ySize + uSize + vSize + alphaBytes == sliceSize, "slice length ledger closes");
            if (sliceSize < 900)
                tailSlices++;
            else
                fullSlices++;
            p += sliceSize;
        }
        check(fullSlices > 0 && tailSlices > 0, "frame has full and short tail slices");
        check(p == frame.length, "slice table covers the whole frame");

        // The external encoder must satisfy the same ledger contracts.
        verifyExternalLedger();
    }

    private static void verifyExternalLedger() throws Exception {
        byte[] frame = readFile(new File(FIXTURE_DIR, "normal.prores"));
        check((frame[20] & 0xff) == 0xc0, "external chroma_type 3 progressive");
        check((frame[25] & 0xf) == 2, "external alpha_info 2");
        int phPos = 156;
        int sliceCount = ((frame[phPos + 5] & 0xff) << 8) | (frame[phPos + 6] & 0xff);
        check(sliceCount == 4, "external frame has four slices (two rows of 8+2 MB)");
        int tablePos = phPos + 8;
        int p = tablePos + (sliceCount << 1);
        for (int i = 0; i < sliceCount; i++) {
            int sliceSize = ((frame[tablePos + 2 * i] & 0xff) << 8) | (frame[tablePos + 2 * i + 1] & 0xff);
            int hdrSize = (frame[p] & 0xff) >> 3;
            int ySize = u16(frame, p + 2);
            int uSize = u16(frame, p + 4);
            int vSize = u16(frame, p + 6);
            check(hdrSize == 8 && ySize > 0 && uSize > 0 && vSize > 0, "external slice header");
            check(hdrSize + ySize + uSize + vSize < sliceSize, "external slice carries alpha bytes");
            p += sliceSize;
        }
        check(p == frame.length, "external slice table covers the frame");
    }

    private static int expectedSliceCount(int mbWidth, int mbHeight) {
        int perRow = mbWidth >> 3;
        for (int i = 0; i < 3; i++)
            perRow += (mbWidth >> i) & 1;
        return perRow * mbHeight;
    }

    private static void verifySliceIsolationAndRowWrap() {
        int w = 18, h = 17;
        int n = w * h;
        short[] alpha = new short[n];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                alpha[y * w + x] = (short) ((y * 1000 + x) & 0xffff);
        int[][] samples = new int[3][n];
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(src, alpha,
                ByteBuffer.allocate(n * 32 + 4096)).getData();
        int cw = (w + 15) & ~15;
        int ch = (h + 15) & ~15;
        short[] got = new short[cw * ch];
        new ProresDecoder().decodeFrameWithAlpha(data, planes(cw * ch), planes(cw * ch), got);

        // No predictor state leaks across slices: every visible sample matches.
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                check((got[y * cw + x] & 0xffff) == (alpha[y * w + x] & 0xffff), "isolated slice sample " + x + ","
                        + y);

        // Padded columns must not bleed into the next raster row.
        check((got[1 * cw + 0] & 0xffff) == (alpha[1 * w] & 0xffff), "next row starts on its own first sample");
        for (int x = w; x < cw; x++)
            check((got[x] & 0xffff) == (alpha[w - 1] & 0xffff), "first-row padding replicates last column");
    }

    private static void verifyRejectedInputs() throws Exception {
        int w = 130, h = 33, n = w * h;
        int[][] samples = new int[3][n];
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV444, 10));
        short[] alpha = new short[n];
        ProresEncoder encoder = new ProresEncoder(ProresEncoder.Profile.HQ, false);
        ByteBuffer good = encoder.encodeFrameWithAlpha(src, alpha, ByteBuffer.allocate(n * 32 + 4096)).getData();
        byte[] frame = new byte[good.remaining()];
        good.duplicate().get(frame);
        int cw = (w + 15) & ~15;
        int ch = (h + 15) & ~15;

        expectIllegalArgument(() -> encoder.encodeFrameWithAlpha(null, alpha, ByteBuffer.allocate(1024)),
                "null picture rejected");
        expectIllegalArgument(() -> encoder.encodeFrameWithAlpha(src, null, ByteBuffer.allocate(1024)),
                "null alpha rejected");
        expectIllegalArgument(() -> encoder.encodeFrameWithAlpha(src, new short[n - 1], ByteBuffer.allocate(1024)),
                "alpha length mismatch rejected");
        Picture yuv422 = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, new int[][] { new int[n],
                new int[n / 2], new int[n / 2] }, ColorSpace.YUV422, 10));
        expectIllegalArgument(() -> encoder.encodeFrameWithAlpha(yuv422, alpha, ByteBuffer.allocate(n * 32)),
                "YUV422 picture rejected");
        ProresEncoder interlaced = new ProresEncoder(ProresEncoder.Profile.HQ, true);
        expectIllegalArgument(() -> interlaced.encodeFrameWithAlpha(src, alpha, ByteBuffer.allocate(n * 32)),
                "interlaced encoder rejected");

        // Encoding must not mutate the color or alpha source arrays.
        byte[][] beforeData = copyBytes(src.getData());
        byte[][] beforeLow = copyBytes(src.getLowBits());
        short[] beforeAlpha = alpha.clone();
        encoder.encodeFrameWithAlpha(src, alpha, ByteBuffer.allocate(n * 32 + 4096));
        for (int plane = 0; plane < 3; plane++) {
            check(java.util.Arrays.equals(beforeData[plane], src.getData()[plane]), "high bytes untouched plane " + plane);
            check(java.util.Arrays.equals(beforeLow[plane], src.getLowBits()[plane]), "low bits untouched plane " + plane);
        }
        check(java.util.Arrays.equals(beforeAlpha, alpha), "alpha source untouched");

        // Truncated frame: the last slice size cannot be satisfied.
        byte[] truncated = new byte[frame.length - 60];
        System.arraycopy(frame, 0, truncated, 0, truncated.length);
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(truncated), planes(cw * ch),
                        planes(cw * ch), new short[cw * ch]),
                "truncated frame rejected");

        // Damaged slice size in the picture slice table.
        byte[] damaged = frame.clone();
        int tablePos = 156 + 8;
        int original = u16(damaged, tablePos);
        damaged[tablePos] = (byte) ((original + 300) >> 8);
        damaged[tablePos + 1] = (byte) (original + 300);
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(damaged), planes(cw * ch),
                        planes(cw * ch), new short[cw * ch]),
                "damaged slice size rejected");

        // Damaged plane length: zero Y size.
        byte[] zeroPlane = frame.clone();
        int slice0 = tablePos + 2 * expectedSliceCount(mbWidth(w), mbHeight(h));
        zeroPlane[slice0 + 2] = 0;
        zeroPlane[slice0 + 3] = 0;
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(zeroPlane), planes(cw * ch),
                        planes(cw * ch), new short[cw * ch]),
                "zero plane length rejected");

        // Slice header without explicit V size on an alpha frame.
        byte[] missingV = frame.clone();
        missingV[slice0] = 0x30;
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(missingV), planes(cw * ch),
                        planes(cw * ch), new short[cw * ch]),
                "missing V length rejected");

        // Undersized output buffers.
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame),
                        new byte[][] { new byte[10], new byte[cw * ch], new byte[cw * ch] }, planes(cw * ch),
                        new short[cw * ch]),
                "small color target rejected");
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), planes(cw * ch),
                        planes(cw * ch), new short[10]),
                "small alpha target rejected");

        // Interlaced input to the new entry point.
        Picture field422 = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(64, 32, new int[][] {
                new int[2048], new int[1024], new int[1024] }, ColorSpace.YUV422, 10));
        ByteBuffer interlacedFrame = new ProresEncoder(ProresEncoder.Profile.HQ, true)
                .encodeFrame(field422, ByteBuffer.allocate(64 * 32 * 16)).getData();
        expectIllegalArgument(
                () -> new ProresDecoder().decodeFrameWithAlpha(interlacedFrame,
                        new byte[][] { new byte[2048], new byte[1024], new byte[1024] }, null, new short[2048]),
                "interlaced decode rejected");
    }

    private static void verifyLegacy422() {
        int w = 64, h = 32;
        int[][] samples = new int[][] { new int[w * h], new int[w * h / 2], new int[w * h / 2] };
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < samples[c].length; i++)
                samples[c][i] = 128 + c * 200 + (i % 17) * 3;
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV422, 10));
        ProresEncoder encoder = new ProresEncoder(ProresEncoder.Profile.HQ, false);
        ByteBuffer data = encoder.encodeFrame(src, ByteBuffer.allocate(w * h * 16)).getData();
        byte[] frame = new byte[data.remaining()];
        data.duplicate().get(frame);

        // Legacy header layout stays byte-compatible.
        check(frame.length == ((frame[0] & 0xff) << 24 | (frame[1] & 0xff) << 16 | (frame[2] & 0xff) << 8
                | (frame[3] & 0xff)), "legacy frame size field");
        check((frame[20] & 0xff) == 0x83, "legacy progressive 4:2:2 flags");
        check((frame[10] & 0xff) == 0 && (frame[11] & 0xff) == 0, "legacy format version 0");
        check((frame[25] & 0xf) == 0, "legacy frame has no alpha");

        byte[][] hi = { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] };
        byte[][] lo = { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] };
        Picture out = new ProresDecoder().decodeFrameHiBD(ByteBuffer.wrap(frame), hi, lo);
        check(out.getColor() == ColorSpace.YUV422, "legacy decode colorspace");
        int maxError = 0;
        int[][] decoded = out.toPictureHiBD().getData();
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < samples[c].length; i++)
                maxError = Math.max(maxError, Math.abs(samples[c][i] - decoded[c][i]));
        check(maxError <= 20, "legacy 4:2:2 round trip error " + maxError);

        // The new entry still accepts ordinary 4:2:2 input and fills opaque.
        byte[][] hi2 = { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] };
        short[] alpha = new short[w * h];
        Picture opaque = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), hi2, null, alpha);
        check(opaque.getColor() == ColorSpace.YUV422, "4:2:2 through alpha entry keeps colorspace");
        for (short v : alpha)
            check((v & 0xffff) == 65535, "ordinary 4:2:2 frame is reported opaque");

        // The plain 8-bit entry point keeps working.
        Picture eightBit = new ProresDecoder().decodeFrame(ByteBuffer.wrap(frame),
                new byte[][] { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] });
        check(eightBit.getColor() == ColorSpace.YUV422, "legacy 8-bit decode colorspace");
    }

    // ------------------------------------------------------------------- main

    private static void verifySampleOutput(File proresFile, File alphaFile) throws Exception {
        byte[] frame = readFile(proresFile);
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(ByteBuffer.wrap(frame));
        check(fh.width == SAMPLE_WIDTH && fh.height == SAMPLE_HEIGHT, "sample frame display dimensions");
        check(fh.chromaType == 3, "sample frame chroma_type 3");
        check(fh.alphaInfo == 2, "sample frame alpha_info 2");
        check(fh.version == 1, "sample frame format version 1");
        check(fh.frameType == 0, "sample frame is progressive");

        int w = SAMPLE_WIDTH;
        int h = SAMPLE_HEIGHT;
        int cw = (w + 15) & ~15;
        int ch = (h + 15) & ~15;
        byte[][] target = planes(cw * ch);
        byte[][] lowBits = planes(cw * ch);
        short[] alpha = new short[cw * ch];
        Picture pic = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), target, lowBits, alpha);
        check(pic.getCroppedWidth() == w && pic.getCroppedHeight() == h, "sample crop survives the round trip");

        int maxError = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int i = y * cw + x;
                maxError = Math.max(maxError,
                        Math.abs(tenBit(target[0][i], lowBits[0][i]) - sampleY(x, y)));
                maxError = Math.max(maxError,
                        Math.abs(tenBit(target[1][i], lowBits[1][i]) - sampleU(x, y)));
                maxError = Math.max(maxError,
                        Math.abs(tenBit(target[2][i], lowBits[2][i]) - sampleV(x, y)));
            }
        check(maxError <= 20, "sample color content error " + maxError);

        byte[] raw = readFile(alphaFile);
        check(raw.length == w * h * 2, "visible alpha file holds exactly the display rectangle");
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int fileIndex = y * w + x;
                int got = (raw[2 * fileIndex] & 0xff) | ((raw[2 * fileIndex + 1] & 0xff) << 8);
                check(got == sampleAlpha(x, y), "sample alpha content at " + x + "," + y);
                check(got == (alpha[y * cw + x] & 0xffff), "alpha file matches decoded plane at " + x + "," + y);
            }
    }

    // ----------------------------------------------------------------- helpers

    private static int mbWidth(int width) {
        return (width + 15) >> 4;
    }

    private static int mbHeight(int height) {
        return (height + 15) >> 4;
    }

    private static byte[][] planes(int size) {
        return new byte[][] { new byte[size], new byte[size], new byte[size] };
    }

    private static byte[][] copyBytes(byte[][] src) {
        byte[][] out = new byte[src.length][];
        for (int i = 0; i < src.length; i++)
            out[i] = src[i].clone();
        return out;
    }

    private static int tenBit(byte high, byte low) {
        return ((high + 128) << 2) + low;
    }

    private static int u16(byte[] b, int offset) {
        return ((b[offset] & 0xff) << 8) | (b[offset + 1] & 0xff);
    }

    private static int le16(byte[] b, int sample) {
        return (b[2 * sample] & 0xff) | ((b[2 * sample + 1] & 0xff) << 8);
    }

    private static byte[] readFile(File file) throws Exception {
        try (DataInputStream in = new DataInputStream(new FileInputStream(file))) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            for (int r; (r = in.read(buf)) > 0;)
                out.write(buf, 0, r);
            return out.toByteArray();
        }
    }

    private static void expectIllegalArgument(Runnable runnable, String message) {
        boolean threw = false;
        try {
            runnable.run();
        } catch (IllegalArgumentException e) {
            threw = true;
        }
        check(threw, message);
    }
}
