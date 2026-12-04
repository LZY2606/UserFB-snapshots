package org.jcodec.codecs.prores;

import static task_support.Check.check;

import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.util.Random;

import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.PictureHiBD;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.Rect;

/**
 * Wire-level tests for progressive ProRes 4444 color, alpha and framing.
 *
 * The color group decodes the bundled external quad-color frame and compares
 * every sample against the independently supplied yuv444p10le planes. The
 * alpha group decodes the bundled normal frame against normal.alpha16le, then
 * exercises the new encoder against a mixed set of 16-bit alpha patterns and
 * reads a few raw alpha codewords by hand. The boundaries group checks the
 * slice/size bookkeeping, slice isolation, rejection of corrupt input and the
 * unchanged 4:2:2 path.
 */
public final class Prores4444Test {

    private static final String FIXTURES = "task_support/fixtures";

    // ------------------------------------------------------------------
    // color
    // ------------------------------------------------------------------

    public static void color() throws IOException {
        externalQuadColor();
        externalQuadAlphaInfo();
        fullResolutionChromaPattern();
        nonMacroblockEdges();
    }

    private static void externalQuadColor() throws IOException {
        byte[] frame = Files.readAllBytes(new File(FIXTURES, "quad-color.prores").toPath());
        short[] reference = readLe16(new File(FIXTURES, "quad-color.yuv444p10le"), 3 * 16 * 16);
        check(reference.length == 3 * 16 * 16, "quad-color reference must have three 16x16 planes");

        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(ByteBuffer.wrap(frame));
        check(fh.chromaType == 3, "quad-color must be a 4:4:4 frame");
        check(fh.width == 16 && fh.height == 16, "quad-color must be 16x16");

        int cw = 16, ch = 16;
        byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        byte[][] low = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        short[] alpha = new short[cw * ch];
        Picture out = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), high, low, alpha);
        check(out.getColor() == ColorSpace.YUV444, "quad-color decoded color space must be YUV444");
        check(out.getCroppedWidth() == 16 && out.getCroppedHeight() == 16, "quad-color visible size must be 16x16");

        int[][] decoded = out.toPictureHiBD().getData();
        int maxErr = 0;
        for (int pl = 0; pl < 3; pl++) {
            for (int y = 0; y < 16; y++) {
                for (int x = 0; x < 16; x++) {
                    int want = reference[pl * 256 + y * 16 + x] & 0xffff;
                    int got = decoded[pl][y * cw + x];
                    maxErr = Math.max(maxErr, Math.abs(want - got));
                }
            }
        }
        check(maxErr <= 20, "quad-color external frame per-sample error " + maxErr + " must not exceed 20");

        // Exact quadrant positions, independently derived from the raw planes.
        check(decoded[1][0] == 200, "U top-left quadrant must be 200");
        check(decoded[1][8 * cw] == 600, "U bottom-left quadrant must be 600");
        check(decoded[1][8] == 400, "U top-right quadrant must be 400");
        check(decoded[1][8 * cw + 8] == 800, "U bottom-right quadrant must be 800");
        check(decoded[2][0] == 250, "V top-left quadrant must be 250");
        check(decoded[2][8 * cw] == 650, "V bottom-left quadrant must be 650");
        check(decoded[2][8] == 450, "V top-right quadrant must be 450");
        check(decoded[2][8 * cw + 8] == 850, "V bottom-right quadrant must be 850");
        check(decoded[0][0] == 512, "luma of the external frame must stay at 512");
    }

    private static void externalQuadAlphaInfo() throws IOException {
        byte[] frame = Files.readAllBytes(new File(FIXTURES, "quad-color.prores").toPath());
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(ByteBuffer.wrap(frame));
        check(fh.alphaInfo == 2 && fh.version == 1, "quad-color declares 16-bit alpha and version 1");
        // The frame carries an all-opaque alpha plane encoded as one long run.
        short[] alpha = new short[16 * 16];
        new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame),
                new byte[][] { new byte[256], new byte[256], new byte[256] }, null, alpha);
        check(isAll(alpha, 65535), "quad-color alpha must decode to full opacity");
    }

    /** Full-resolution chroma quadrants plus low bits on a non-macroblock size. */
    private static void fullResolutionChromaPattern() {
        int w = 21, h = 13;
        int[][] planes = new int[3][w * h];
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                int i = y * w + x;
                planes[0][i] = 400 + ((x * 3 + y * 5) & 0x1ff);
                planes[1][i] = 200 + ((x * 11) & 0xff);
                planes[2][i] = 300 + ((y * 17) & 0xff);
            }
        }
        short[] alpha = new short[w * h];
        for (int i = 0; i < alpha.length; i++)
            alpha[i] = (short) ((i * 7919) & 0xffff);
        Picture picture = toPicture(w, h, planes, w, h);

        ByteBuffer buffer = ByteBuffer.allocate(w * h * 48 + 2048);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrameWithAlpha(picture, alpha,
                buffer).getData();

        int cw = (w + 15) & ~0xf, ch = (h + 15) & ~0xf;
        byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        byte[][] low = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        short[] decodedAlpha = new short[cw * ch];
        Picture out = new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(), high, low, decodedAlpha);
        int[][] decoded = out.toPictureHiBD().getData();
        int maxErr = 0;
        for (int pl = 0; pl < 3; pl++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    maxErr = Math.max(maxErr, Math.abs(planes[pl][y * w + x] - decoded[pl][y * cw + x]));
        check(maxErr <= 20, "round-trip 4:4:4 color error " + maxErr + " must not exceed 20");
        check(out.getCroppedWidth() == w && out.getCroppedHeight() == h, "round-trip visible size must match input");
        int alphaErr = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                alphaErr = Math.max(alphaErr, Math.abs((alpha[y * w + x] & 0xffff) - (decodedAlpha[y * cw + x] & 0xffff)));
        check(alphaErr == 0, "round-trip alpha must be lossless (max " + alphaErr + ")");
    }

    /** Odd right and bottom edges must replicate without corrupting neighbours. */
    private static void nonMacroblockEdges() {
        int w = 18, h = 17;
        int[][] planes = new int[3][w * h];
        for (int pl = 0; pl < 3; pl++)
            for (int i = 0; i < w * h; i++)
                planes[pl][i] = 512 + ((i * (pl + 3)) % 251);
        short[] alpha = new short[w * h];
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                alpha[y * w + x] = (short) (((x == w - 1 ? 65000 : 3) + y * 100) & 0xffff);
        Picture picture = toPicture(w, h, planes, w, h);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 2048)).getData();

        int cw = 32, ch = 32;
        byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        byte[][] low = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        short[] decodedAlpha = new short[cw * ch];
        Picture out = new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(), high, low, decodedAlpha);
        check(out.getCroppedWidth() == 18 && out.getCroppedHeight() == 17, "edge crop must hide padding");

        int[][] decoded = out.toPictureHiBD().getData();
        int maxErr = 0;
        for (int pl = 0; pl < 3; pl++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    maxErr = Math.max(maxErr, Math.abs(planes[pl][y * w + x] - decoded[pl][y * cw + x]));
        check(maxErr <= 20, "edge color error " + maxErr + " must not exceed 20");
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                check((decodedAlpha[y * cw + x] & 0xffff) == (alpha[y * w + x] & 0xffff),
                        "edge alpha mismatch at " + x + "," + y);
        // The padding columns inside the storage width must not leak into the
        // next visible row.
        check((decodedAlpha[0 * cw + w] & 0xffff) == (alpha[0 * w + w - 1] & 0xffff),
                "padding column must replicate the last visible sample");
    }

    // ------------------------------------------------------------------
    // alpha
    // ------------------------------------------------------------------

    public static void alpha() throws IOException {
        externalFixture();
        losslessPatterns();
        longRunAndTail();
        eightBitPath();
        rawCodewords();
        untouchedSources();
    }

    private static void externalFixture() throws IOException {
        byte[] frame = Files.readAllBytes(new File(FIXTURES, "normal.prores").toPath());
        short[] reference = readLe16(new File(FIXTURES, "normal.alpha16le"), 160 * 32);
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(ByteBuffer.wrap(frame));
        check(fh.alphaInfo == 2 && fh.version == 1, "normal.prores must declare 16-bit alpha, version 1");
        check(fh.chromaType == 3 && fh.width == 160 && fh.height == 32, "normal.prores must be 160x32 4:4:4");

        int cw = 160, ch = 32;
        byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        short[] alpha = new short[cw * ch];
        new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), high, null, alpha);
        int bad = 0;
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 160; x++) {
                int want = reference[y * 160 + x] & 0xffff;
                if ((alpha[y * cw + x] & 0xffff) != want)
                    bad++;
            }
        check(bad == 0, "external 16-bit alpha must decode exactly, mismatches " + bad);
        check((alpha[0] & 0xffff) == 65535, "external alpha predictor must start from 65535");
        check((alpha[16 * cw] & 0xffff) == 0, "external alpha chunk boundary must restart at 0");
    }

    private static void losslessPatterns() {
        int w = 40, h = 23;
        short[] alpha = new short[w * h];
        for (int i = 0; i < alpha.length; i++) {
            int group = i % 8;
            if (group == 0)
                alpha[i] = 0;
            else if (group == 1)
                alpha[i] = (short) 0xffff;
            else if (group == 2)
                alpha[i] = 1;
            else if (group == 3)
                alpha[i] = (short) 65534;
            else if (group == 4)
                alpha[i] = (short) ((i & 1) == 0 ? 0xff : 0);
            else if (group == 5)
                alpha[i] = (short) ((i * 65521) & 0xffff);
            else if (group == 6)
                alpha[i] = (short) (4000 + (i % 40));
            else
                alpha[i] = (short) (60000 - (i % 40));
        }
        int[][] planes = uniformPlanes(w, h, 512, 800, 300);
        Picture picture = toPicture(w, h, planes, w, h);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 4096)).getData();
        int cw = (w + 15) & ~0xf, ch = (h + 15) & ~0xf;
        short[] decoded = new short[cw * ch];
        new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(),
                new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] }, null, decoded);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                check((decoded[y * cw + x] & 0xffff) == (alpha[y * w + x] & 0xffff),
                        "encoded alpha must survive exactly at " + x + "," + y);
    }

    private static void longRunAndTail() {
        // One slice is 16 wide after the tail split; use a frame whose first
        // slice alone needs a split long run and whose last slice ends with a
        // maximal run.
        int w = 160, h = 32;
        short[] alpha = new short[w * h];
        for (int i = 0; i < alpha.length; i++)
            alpha[i] = (short) (i < 2047 ? 0x4141 : (i < 5000 ? 0x7777 : (i % 13 == 0 ? i : 0x7777)));
        Picture picture = toPicture(w, h, uniformPlanes(w, h, 512, 512, 512), w, h);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 4096)).getData();
        short[] decoded = new short[w * h];
        new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(),
                new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, decoded);
        int bad = 0;
        for (int i = 0; i < alpha.length; i++)
            if ((decoded[i] & 0xffff) != (alpha[i] & 0xffff))
                bad++;
        check(bad == 0, "long runs and tail must round-trip exactly, mismatches " + bad);
    }

    private static void eightBitPath() {
        int w = 16, h = 16;
        short[] alpha = new short[w * h];
        for (int i = 0; i < alpha.length; i++)
            alpha[i] = (short) ((i % 7 == 0 ? 255 : i % 3 == 0 ? 0 : i % 256) * 257);
        Picture picture = toPicture(w, h, uniformPlanes(w, h, 512, 512, 512), w, h);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlphaDepth(picture, alpha, ByteBuffer.allocate(w * h * 64 + 4096), 1).getData();
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(encoded.duplicate());
        check(fh.alphaInfo == 1, "8-bit alpha frame must declare alpha_info 1");
        short[] decoded = new short[w * h];
        new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(),
                new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, decoded);
        for (int i = 0; i < alpha.length; i++)
            check((decoded[i] & 0xffff) == (alpha[i] & 0xffff), "8-bit alpha must expand by 257 at " + i);
    }

    /** Reads a few raw alpha codewords independently of the codec classes. */
    private static void rawCodewords() {
        // A long-form zero delta, then a run of 5, then a short negative
        // delta (no extra control bit follows a run), then a run of 1.
        StringBuilder bits = new StringBuilder();
        bits.append('1');
        for (int i = 0; i < 16; i++)
            bits.append('0'); // first delta 0 -> 65535
        bits.append('0');
        bits.append("0101"); // run of 5 -> samples 1..5
        bits.append('0');
        bits.append("0000001"); // short form, code 1: magnitude 1, sign 1 -> -1
        bits.append('0');
        bits.append("0001"); // run of 1 -> sample 7
        byte[] crafted = toBytes(bits);
        int[] out = ProresDecoder.decodeAlpha(crafted, 8, 16);
        check((out[0] & 0xffff) == 65535, "manual first sample must be 65535");
        for (int i = 1; i <= 5; i++)
            check((out[i] & 0xffff) == 65535, "manual run sample " + i + " must stay 65535");
        check((out[6] & 0xffff) == 65534, "manual short negative delta must decrement by one");
        check((out[7] & 0xffff) == 65534, "manual trailing sample must repeat");

        // A positive long-form delta then a run, each independently derived.
        StringBuilder bits2 = new StringBuilder();
        bits2.append('1');
        bits2.append(Integer.toBinaryString(0x10000 | 0x0100).substring(1)); // +256
        bits2.append('0');
        bits2.append("0111"); // run of 7
        byte[] crafted2 = toBytes(bits2);
        int[] out2 = ProresDecoder.decodeAlpha(crafted2, 8, 16);
        check((out2[0] & 0xffff) == ((65535 + 256) & 0xffff), "manual long-form delta must add 256");
        for (int i = 1; i <= 7; i++)
            check((out2[i] & 0xffff) == ((65535 + 256) & 0xffff), "manual second run must hold the value");

        // A run longer than the rectangle must be rejected.
        StringBuilder over = new StringBuilder();
        over.append('1');
        for (int i = 0; i < 16; i++)
            over.append('0');
        over.append('0');
        over.append("0000");
        over.append("11111111111"); // run 2047 into a 4-sample rectangle
        byte[] overBytes = toBytes(over);
        try {
            ProresDecoder.decodeAlpha(overBytes, 4, 16);
            check(false, "an alpha run past the rectangle must fail");
        } catch (IllegalArgumentException e) {
            check(true, "run overflow rejected: " + e.getMessage());
        }
    }

    private static void untouchedSources() {
        int w = 30, h = 20;
        int[][] planes = uniformPlanes(w, h, 300, 700, 500);
        short[] alpha = new short[w * h];
        for (int i = 0; i < alpha.length; i++)
            alpha[i] = (short) ((i * 41) & 0xffff);
        Picture picture = toPicture(w, h, planes, w, h);
        byte[] beforeY = picture.getPlaneData(0).clone();
        byte[] beforeLow = picture.getLowBits()[0].clone();
        short[] beforeAlpha = alpha.clone();
        new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 4096));
        check(java.util.Arrays.equals(beforeY, picture.getPlaneData(0)), "encoding must not modify color data");
        check(java.util.Arrays.equals(beforeLow, picture.getLowBits()[0]), "encoding must not modify low bits");
        check(java.util.Arrays.equals(beforeAlpha, alpha), "encoding must not modify alpha");
    }

    // ------------------------------------------------------------------
    // boundaries
    // ------------------------------------------------------------------

    public static void boundaries() throws IOException {
        sliceLedger();
        multipleFullSlicesAndTail();
        sliceIsolation();
        encoderValidation();
        corruptFrames();
        interlacedRejected();
        legacy422();
    }

    private static void encoderValidation() {
        final int w = 16, h = 16;
        final Picture yuv444 = toPicture(w, h, uniformPlanes(w, h, 512, 512, 512), w, h);
        final Picture yuv422 = Picture.create(w, h, ColorSpace.YUV422);
        final short[] alpha = new short[w * h];

        expectReject("interlaced encoder", () -> new ProresEncoder(ProresEncoder.Profile.HQ, true)
                .encodeFrameWithAlpha(yuv444, alpha, ByteBuffer.allocate(w * h * 32)));
        expectReject("4:2:2 picture", () -> new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(yuv422, alpha, ByteBuffer.allocate(w * h * 32)));
        expectReject("null alpha", () -> new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(yuv444, null, ByteBuffer.allocate(w * h * 32)));
        expectReject("short alpha", () -> new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(yuv444, new short[w * h - 1], ByteBuffer.allocate(w * h * 32)));
        expectReject("null output", () -> new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(yuv444, alpha, null));

        // A picture without low-bit planes must still be accepted (8-bit
        // representation) and round-trip through the decoder.
        Picture noLow = Picture.create(w, h, ColorSpace.YUV444);
        ByteBuffer buffer = ByteBuffer.allocate(w * h * 32);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(noLow, alpha, buffer).getData();
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(encoded.duplicate());
        check(fh.chromaType == 3 && fh.alphaInfo == 2, "8-bit-represented picture must encode as 4444");
        short[] decoded = new short[w * h];
        new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(),
                new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, decoded);
        check(isAll(decoded, 0), "uniform zero alpha must round-trip");

        // A picture with mismatched storage/display macroblock grids is rejected.
        expectReject("mismatched crop", () -> {
            Picture odd = Picture.createCroppedHiBD(17, 16, 2, ColorSpace.YUV444, new Rect(0, 0, 16, 16));
            new ProresEncoder(ProresEncoder.Profile.HQ, false)
                    .encodeFrameWithAlpha(odd, new short[17 * 16], ByteBuffer.allocate(17 * 16 * 32));
        });
    }

    private static void sliceLedger() throws IOException {
        byte[] frame = Files.readAllBytes(new File(FIXTURES, "normal.prores").toPath());
        ByteBuffer buffer = ByteBuffer.wrap(frame);
        int frameSize = buffer.getInt(0);
        check(frameSize == frame.length, "frame header size must close with the byte count");
        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(buffer);
        check(fh.payloadSize == frame.length - 156, "payload size must be frame minus headers");
        int pictureStart = 156;
        int sliceCount = buffer.getShort(pictureStart + 5) & 0xffff;
        int sliceTable = pictureStart + 8;
        int sum = 0;
        for (int i = 0; i < sliceCount; i++)
            sum += buffer.getShort(sliceTable + 2 * i) & 0xffff;
        check(sum == fh.payloadSize - 8 - 2 * sliceCount, "slice sizes must close the payload");
        check(sliceCount == 4, "160x32 splits into 8+2 macroblocks over two rows");
        check((buffer.get(pictureStart + 7) & 0xff) >> 4 == 3, "default slice log2 width must be 3");

        // Per-slice V is explicitly present (8-byte header) and the length
        // fields are unsigned.
        int p = pictureStart + 8 + 2 * sliceCount;
        for (int i = 0; i < sliceCount; i++) {
            int size = buffer.getShort(sliceTable + 2 * i) & 0xffff;
            int hdr = (frame[p] & 0xff) >> 3;
            check(hdr == 8, "444 frame slice header must be 8 bytes");
            int y = buffer.getShort(p + 2) & 0xffff;
            int u = buffer.getShort(p + 4) & 0xffff;
            int v = buffer.getShort(p + 6) & 0xffff;
            check(size >= hdr + y + u + v, "slice sizes and planes must not overrun the slice");
            p += size;
        }
        check(p == frame.length, "slice walk must end at the frame end");
    }

    private static void multipleFullSlicesAndTail() {
        for (int[] dims : new int[][] { { 130, 33 }, { 160, 32 }, { 18, 17 }, { 33, 130 } }) {
            int w = dims[0], h = dims[1];
            int[][] planes = uniformPlanes(w, h, 512 + w, 300 + h, 600);
            short[] alpha = new short[w * h];
            for (int i = 0; i < alpha.length; i++)
                alpha[i] = (short) (((i / 3) * 101) & 0xffff);
            Picture picture = toPicture(w, h, planes, w, h);
            ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                    .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 8192)).getData();
            ByteBuffer bb = encoded.duplicate();
            int frameSize = bb.getInt(0);
            check(frameSize == encoded.remaining(), w + "x" + h + " frame size must close");
            ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(bb.duplicate());
            check(fh.alphaInfo == 2 && fh.chromaType == 3, w + "x" + h + " must declare 4444");
            int mbWidth = (w + 15) >> 4, mbHeight = (h + 15) >> 4;
            int expectedSlices = 0;
            for (int row = 0; row < mbHeight; row++) {
                int left = mbWidth;
                while (left > 0) {
                    int n = 8;
                    while (n > left)
                        n >>= 1;
                    expectedSlices++;
                    left -= n;
                }
            }
            int count = bb.duplicate().getShort(156 + 5) & 0xffff;
            check(count == expectedSlices, w + "x" + h + " must have the expected slice count " + expectedSlices);
            int table = 156 + 8;
            int sum = 0;
            for (int i = 0; i < count; i++)
                sum += bb.getShort(table + 2 * i) & 0xffff;
            check(sum == fh.payloadSize - 8 - 2 * count, w + "x" + h + " slice table must close");

            int cw = (w + 15) & ~0xf, ch = (h + 15) & ~0xf;
            int[] cols = new int[cw * ch];
            short[] decoded = new short[cw * ch];
            byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
            Picture out = new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(), high, null, decoded);
            check(out.getCroppedWidth() == w && out.getCroppedHeight() == h, w + "x" + h + " crop must be exact");
            check(out.getColor() == ColorSpace.YUV444, w + "x" + h + " must decode as 444");
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++)
                    check((decoded[y * cw + x] & 0xffff) == (alpha[y * w + x] & 0xffff),
                            w + "x" + h + " alpha must survive at " + x + "," + y);
        }
    }

    private static void sliceIsolation() {
        int w = 160, h = 32;
        short[] alpha = new short[w * h];
        // First slice region and second slice region start with different
        // values, so a leaked predictor would corrupt the second slice start.
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                alpha[y * w + x] = (short) (x < 128 ? 0x1111 : 0x8888);
        Picture picture = toPicture(w, h, uniformPlanes(w, h, 512, 512, 512), w, h);
        ByteBuffer encoded = new ProresEncoder(ProresEncoder.Profile.HQ, false)
                .encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(w * h * 64 + 8192)).getData();
        int cw = w;
        short[] decoded = new short[cw * h];
        new ProresDecoder().decodeFrameWithAlpha(encoded.duplicate(),
                new byte[][] { new byte[cw * h], new byte[cw * h], new byte[cw * h] }, null, decoded);
        check((decoded[0] & 0xffff) == 0x1111, "first slice must start at 0x1111");
        check((decoded[128] & 0xffff) == 0x8888, "second slice must restart its predictor, not carry 0x1111");
        for (int y = 0; y < h; y++)
            check((decoded[y * cw + 127] & 0xffff) == 0x1111, "first slice row " + y + " must stay in its region");
        check((decoded[16 * cw] & 0xffff) == 0x1111, "row 16 must belong to the second macroblock row, not leak");
    }

    private static void corruptFrames() throws IOException {
        byte[] good = Files.readAllBytes(new File(FIXTURES, "quad-color.prores").toPath());
        int w = 16, h = 16;
        final ProresDecoder decoder = new ProresDecoder();

        // Missing plane.
        expectReject("missing plane", () -> decoder.decodeFrameWithAlpha(ByteBuffer.wrap(good),
                new byte[][] { new byte[w * h], null, new byte[w * h] }, null, new short[w * h]));

        // Short alpha destination.
        expectReject("short alpha buffer", () -> decoder.decodeFrameWithAlpha(ByteBuffer.wrap(good),
                new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, new short[w * h - 1]));

        // Truncated payload.
        expectReject("truncated frame", () -> {
            byte[] cut = new byte[good.length - 12];
            System.arraycopy(good, 0, cut, 0, cut.length);
            ByteBuffer bb = ByteBuffer.wrap(cut);
            bb.putInt(0, cut.length);
            decoder.decodeFrameWithAlpha(bb,
                    new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, new short[w * h]);
        });

        // Slice size table that does not close against the payload.
        expectReject("slice table mismatch", () -> {
            byte[] b = good.clone();
            ByteBuffer bb = ByteBuffer.wrap(b);
            int sliceTable = 156 + 8;
            bb.putShort(sliceTable, (short) ((bb.getShort(sliceTable) & 0xffff) + 1));
            decoder.decodeFrameWithAlpha(bb,
                    new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, new short[w * h]);
        });

        // Inner V length field that no longer matches the slice size.
        expectReject("inner V length", () -> {
            byte[] b = good.clone();
            ByteBuffer bb = ByteBuffer.wrap(b);
            int sliceStart = 156 + 8 + 2;
            bb.putShort(sliceStart + 6, (short) 500);
            decoder.decodeFrameWithAlpha(bb,
                    new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, new short[w * h]);
        });

        // Alpha bitstream truncated mid-slice.
        expectReject("truncated alpha", () -> {
            byte[] b = good.clone();
            // Turn quad-color into a 16-bit alpha frame with only a few alpha bytes.
            b[25] = 2; // alpha_info = 2
            b[20] = (byte) ((b[20] & 0x3f) | 0xc0);
            ByteBuffer bb = ByteBuffer.wrap(b);
            int sliceStart = 156 + 8 + 2;
            int size = bb.getShort(156 + 8) & 0xffff;
            int hdr = (b[sliceStart] & 0xff) >> 3;
            int y = bb.getShort(sliceStart + 2) & 0xffff;
            int u = bb.getShort(sliceStart + 4) & 0xffff;
            int v = bb.getShort(sliceStart + 6) & 0xffff;
            int alphaOff = sliceStart + hdr + y + u + v;
            int alphaLen = sliceStart + size - alphaOff;
            // Remove most alpha bytes while keeping a valid slice header.
            int keep = 2;
            byte[] nb = new byte[b.length - (alphaLen - keep)];
            System.arraycopy(b, 0, nb, 0, alphaOff + keep);
            bb = ByteBuffer.wrap(nb);
            bb.putInt(0, nb.length);
            bb.putShort(156 + 8, (short) (size - (alphaLen - keep)));
            decoder.decodeFrameWithAlpha(bb,
                    new byte[][] { new byte[w * h], new byte[w * h], new byte[w * h] }, null, new short[w * h]);
        });
    }

    private static void interlacedRejected() throws IOException {
        byte[] good = Files.readAllBytes(new File(FIXTURES, "quad-color.prores").toPath());
        byte[] inter = good.clone();
        inter[20] = (byte) ((inter[20] & 0x3f) | (1 << 2)); // frameType = 1
        final ProresDecoder decoder = new ProresDecoder();
        expectReject("interlaced input", () -> decoder.decodeFrameWithAlpha(ByteBuffer.wrap(inter),
                new byte[][] { new byte[256], new byte[256], new byte[256] }, null, new short[256]));
    }

    private static void legacy422() {
        int w = 64, h = 32;
        int[][] samples = new int[][] { new int[w * h], new int[w * h / 2], new int[w * h / 2] };
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < samples[c].length; i++)
                samples[c][i] = 128 + c * 200 + (i % 17) * 3;
        Picture src = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(w, h, samples, ColorSpace.YUV422, 10));
        ByteBuffer buffer = ByteBuffer.allocate(w * h * 16);
        ByteBuffer data = new ProresEncoder(ProresEncoder.Profile.HQ, false).encodeFrame(src, buffer).getData();
        byte[] bytes = new byte[data.remaining()];
        data.duplicate().get(bytes);
        check(bytes[4] == 'i' && bytes[5] == 'c' && bytes[6] == 'p' && bytes[7] == 'f', "legacy frame signature");
        check(bytes[25] == 0x20, "legacy 4:2:2 pixel format byte stays 0x20");
        check(((bytes[20] >> 6) & 3) == 2, "legacy 4:2:2 chroma_type stays 2");

        byte[][] high = new byte[][] { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] };
        byte[][] low = new byte[][] { new byte[w * h], new byte[w * h / 2], new byte[w * h / 2] };
        Picture out = new ProresDecoder().decodeFrameHiBD(data.duplicate(), high, low);
        check(out.getColor() == ColorSpace.YUV422, "legacy decode must remain 4:2:2");
        int[][] decoded = out.toPictureHiBD().getData();
        int maxErr = 0;
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < samples[c].length; i++)
                maxErr = Math.max(maxErr, Math.abs(samples[c][i] - decoded[c][i]));
        check(maxErr <= 20, "legacy 4:2:2 round-trip error " + maxErr + " must stay within 20");

        short[] alpha = new short[w * h];
        Picture viaNew = new ProresDecoder().decodeFrameWithAlpha(data.duplicate(), high, low, alpha);
        check(viaNew.getColor() == ColorSpace.YUV422, "new decoder must return 4:2:2 for legacy input");
        int bad = 0;
        for (int i = 0; i < alpha.length; i++)
            if ((alpha[i] & 0xffff) != 65535)
                bad++;
        check(bad == 0, "alpha of a legacy 4:2:2 frame must be 65535, mismatches " + bad);
    }

    // ------------------------------------------------------------------
    // helpers
    // ------------------------------------------------------------------

    private static void expectReject(String name, Runnable action) {
        try {
            action.run();
            check(false, name + " must be rejected");
        } catch (IllegalArgumentException e) {
            check(true, name + " rejected: " + e.getMessage());
        } catch (RuntimeException e) {
            check(true, name + " rejected: " + e.getMessage());
        }
    }

    private static boolean isAll(short[] values, int value) {
        for (short v : values)
            if ((v & 0xffff) != value)
                return false;
        return true;
    }

    private static int[][] uniformPlanes(int w, int h, int y, int u, int v) {
        int[][] planes = new int[3][w * h];
        for (int i = 0; i < w * h; i++) {
            planes[0][i] = y;
            planes[1][i] = u;
            planes[2][i] = v;
        }
        return planes;
    }

    static Picture toPicture(int storageWidth, int storageHeight, int[][] planes, int displayWidth,
            int displayHeight) {
        Picture picture = Picture.createCroppedHiBD(storageWidth, storageHeight, 2, ColorSpace.YUV444,
                new Rect(0, 0, displayWidth, displayHeight));
        for (int pl = 0; pl < 3; pl++) {
            byte[] data = picture.getPlaneData(pl);
            byte[] low = picture.getLowBits()[pl];
            for (int i = 0; i < storageWidth * storageHeight; i++) {
                int value = planes[pl][Math.min(i, planes[pl].length - 1)] & 0x3ff;
                int round = Math.max(0, Math.min(255, (value + 2) >> 2));
                data[i] = (byte) (round - 128);
                low[i] = (byte) (value - (round << 2));
            }
        }
        return picture;
    }

    private static short[] readLe16(File file, int count) throws IOException {
        byte[] bytes = Files.readAllBytes(file.toPath());
        ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        short[] out = new short[count];
        for (int i = 0; i < count && i * 2 + 1 < bytes.length; i++)
            out[i] = bb.getShort(i * 2);
        return out;
    }

    private static byte[] toBytes(StringBuilder bits) {
        while (bits.length() % 8 != 0)
            bits.append('0');
        byte[] bytes = new byte[bits.length() / 8];
        for (int i = 0; i < bytes.length; i++) {
            int value = 0;
            for (int j = 0; j < 8; j++)
                value = (value << 1) | (bits.charAt(i * 8 + j) == '1' ? 1 : 0);
            bytes[i] = (byte) value;
        }
        return bytes;
    }
    // ------------------------------------------------------------------
    // standalone verification of the sample program output
    // ------------------------------------------------------------------

    public static void main(String[] args) throws Exception {
        if (args.length != 2) {
            System.err.println("Usage: Prores4444Test <output.prores> <output.alpha16le>");
            System.exit(2);
        }
        int width = 130, height = 33;
        int[][] expectedColor = sampleColor();
        short[] expectedAlpha = sampleAlpha();
        byte[] frame = Files.readAllBytes(new File(args[0]).toPath());
        short[] alphaBytes = readLe16(new File(args[1]), width * height);

        ProresConsts.FrameHeader fh = ProresDecoder.readFrameHeader(ByteBuffer.wrap(frame));
        check(fh.chromaType == 3 && fh.alphaInfo == 2 && fh.version == 1, "sample frame must be ProRes 4444 with alpha");
        check(fh.width == width && fh.height == height, "sample frame must be 130x33");

        int cw = (width + 15) & ~0xf, ch = (height + 15) & ~0xf;
        byte[][] high = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        byte[][] low = new byte[][] { new byte[cw * ch], new byte[cw * ch], new byte[cw * ch] };
        short[] decodedAlpha = new short[cw * ch];
        Picture out = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), high, low, decodedAlpha);
        int[][] decoded = out.toPictureHiBD().getData();
        int maxErr = 0;
        for (int pl = 0; pl < 3; pl++)
            for (int y = 0; y < height; y++)
                for (int x = 0; x < width; x++)
                    maxErr = Math.max(maxErr, Math.abs(expectedColor[pl][y * width + x] - decoded[pl][y * cw + x]));
        check(maxErr <= 20, "sample color error " + maxErr + " must not exceed 20");
        int bad = 0;
        for (int i = 0; i < width * height; i++) {
            if ((alphaBytes[i] & 0xffff) != (expectedAlpha[i] & 0xffff))
                bad++;
            if ((decodedAlpha[(i / width) * cw + (i % width)] & 0xffff) != (expectedAlpha[i] & 0xffff))
                bad++;
        }
        check(bad == 0, "sample alpha must match the written pattern, mismatches " + bad);
        System.out.println("PROGRES4444_SAMPLE_VERIFIED colorError=" + maxErr + " alphaMismatches=" + bad);
    }

    private static int[][] sampleColor() {
        int[][] planes = new int[3][130 * 33];
        for (int y = 0; y < 33; y++)
            for (int x = 0; x < 130; x++) {
                int i = y * 130 + x;
                planes[0][i] = 64 + x * 3 + y * 4 + ((x & 3) == 0 ? 1 : 0);
                planes[1][i] = 300 + x * 2 + y * 3 + (x & 1);
                planes[2][i] = 500 + x * 2 + y * 5 + (y & 1);
            }
        return planes;
    }

    private static short[] sampleAlpha() {
        short[] alpha = new short[130 * 33];
        for (int i = 0; i < alpha.length; i++) {
            int group = i % 11;
            if (group < 4)
                alpha[i] = (short) 0xffff;
            else if (group < 6)
                alpha[i] = 0;
            else if (group == 6)
                alpha[i] = (short) ((i * 7919) & 0xffff);
            else if (group == 7)
                alpha[i] = (short) (65534 - (i % 5));
            else if (group == 8)
                alpha[i] = 1;
            else
                alpha[i] = (short) ((i * 31) & 0xffff);
        }
        return alpha;
    }
}
