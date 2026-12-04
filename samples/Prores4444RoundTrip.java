import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;

import org.jcodec.codecs.prores.ProresDecoder;
import org.jcodec.codecs.prores.ProresEncoder;
import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.Rect;

/**
 * Writes a 130x33 10-bit YUV444 frame with 16-bit alpha to ProRes 4444 using
 * the new encoder entry point, then reads it back with the matching decoder and
 * stores the visible alpha plane as little-endian unsigned 16-bit samples.
 *
 * Usage: Prores4444RoundTrip &lt;output.prores&gt; &lt;output.alpha16le&gt;
 */
public final class Prores4444RoundTrip {

    private static final int WIDTH = 130;
    private static final int HEIGHT = 33;

    public static void main(String[] args) throws IOException {
        if (args.length != 2) {
            System.err.println("Usage: Prores4444RoundTrip <output.prores> <output.alpha16le>");
            System.exit(2);
        }

        int[][] planes = buildColor();
        short[] alpha = buildAlpha();
        Picture picture = toPicture(planes);

        ByteBuffer buffer = ByteBuffer.allocate(WIDTH * HEIGHT * 24 + 4096);
        ProresEncoder encoder = new ProresEncoder(ProresEncoder.Profile.HQ, false);
        ByteBuffer encoded = encoder.encodeFrameWithAlpha(picture, alpha, buffer).getData();

        byte[] frame = new byte[encoded.remaining()];
        encoded.duplicate().get(frame);
        Files.write(new File(args[0]).toPath(), frame);

        int codedWidth = (WIDTH + 15) & ~0xf;
        int codedHeight = (HEIGHT + 15) & ~0xf;
        byte[][] high = new byte[][] { new byte[codedWidth * codedHeight], new byte[codedWidth * codedHeight],
                new byte[codedWidth * codedHeight] };
        byte[][] low = new byte[][] { new byte[codedWidth * codedHeight], new byte[codedWidth * codedHeight],
                new byte[codedWidth * codedHeight] };
        short[] decodedAlpha = new short[codedWidth * codedHeight];

        Picture decoded = new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), high, low, decodedAlpha);
        if (decoded.getColor() != ColorSpace.YUV444)
            throw new AssertionError("Decoded frame is not YUV444");

        ByteBuffer alphaOut = ByteBuffer.allocate(WIDTH * HEIGHT * 2).order(ByteOrder.LITTLE_ENDIAN);
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++)
                alphaOut.putShort(decodedAlpha[y * codedWidth + x]);
        }
        byte[] alphaBytes = new byte[alphaOut.position()];
        alphaOut.flip();
        alphaOut.get(alphaBytes);
        Files.write(new File(args[1]).toPath(), alphaBytes);

        System.out.println("PROGRES4444_ROUNDTRIP_OK prores=" + frame.length + " alphaSamples=" + (WIDTH * HEIGHT));
    }

    /** Full-resolution 4:4:4 test colour: smooth 10-bit ramps with fine detail. */
    static int[][] buildColor() {
        int[][] planes = new int[3][WIDTH * HEIGHT];
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                int i = y * WIDTH + x;
                planes[0][i] = 64 + x * 3 + y * 4 + ((x & 3) == 0 ? 1 : 0);
                planes[1][i] = 300 + x * 2 + y * 3 + (x & 1);
                planes[2][i] = 500 + x * 2 + y * 5 + (y & 1);
            }
        }
        return planes;
    }

    /** Arbitrary 16-bit alpha covering repeats, runs and large deltas. */
    static short[] buildAlpha() {
        short[] alpha = new short[WIDTH * HEIGHT];
        for (int i = 0; i < alpha.length; i++) {
            int group = i % 11;
            if (group < 4)
                alpha[i] = (short) 0xffff;
            else if (group < 6)
                alpha[i] = (short) 0;
            else if (group == 6)
                alpha[i] = (short) ((i * 7919) & 0xffff);
            else if (group == 7)
                alpha[i] = (short) (65534 - (i % 5));
            else if (group == 8)
                alpha[i] = (short) 1;
            else
                alpha[i] = (short) ((i * 31) & 0xffff);
        }
        return alpha;
    }

    static Picture toPicture(int[][] planes) {
        Picture picture = Picture.createCroppedHiBD(WIDTH, HEIGHT, 2, ColorSpace.YUV444, new Rect(0, 0, WIDTH, HEIGHT));
        for (int pl = 0; pl < 3; pl++) {
            byte[] data = picture.getPlaneData(pl);
            byte[] low = picture.getLowBits()[pl];
            for (int i = 0; i < WIDTH * HEIGHT; i++) {
                int value = planes[pl][i] & 0x3ff;
                int round = Math.max(0, Math.min(255, (value + 2) >> 2));
                data[i] = (byte) (round - 128);
                low[i] = (byte) (value - (round << 2));
            }
        }
        return picture;
    }
}
