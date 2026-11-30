import java.io.DataOutputStream;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;

import org.jcodec.codecs.prores.ProresDecoder;
import org.jcodec.codecs.prores.ProresEncoder;
import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.PictureHiBD;

/**
 * Standalone ProRes 4444 round trip sample.
 *
 * Usage: java Prores4444RoundTrip <out.prores> <out.alpha16le>
 *
 * Builds a progressive 130x33 10-bit YUV 4:4:4 picture together with an
 * arbitrary full 16-bit alpha plane, encodes a ProRes 4444 icpf frame through
 * encodeFrameWithAlpha, decodes it back through decodeFrameWithAlpha and
 * writes the alpha of the visible (non-padded) region as little-endian unsigned
 * 16-bit samples, one row after another.
 */
public class Prores4444RoundTrip {

    public static final int WIDTH = 130;
    public static final int HEIGHT = 33;

    public static int expectedY(int x, int y) {
        return 64 + ((x * 7 + y * 11) % 900);
    }

    public static int expectedU(int x, int y) {
        return 256 + ((x * 13 + y * 5) % 600);
    }

    public static int expectedV(int x, int y) {
        return 256 + ((x * 17 + y * 3) % 600);
    }

    public static int expectedAlpha(int x, int y) {
        if (x == 0)
            return (y & 1) == 0 ? 0 : 65535;
        if (y == 10 && x >= 5 && x <= 19)
            return 50000; // 15-sample run
        if (y == 11 && x >= 5 && x <= 20)
            return 50001; // 16-sample run
        if (y == HEIGHT - 1 && x >= WIDTH - 17)
            return 4242; // 17-sample run spanning the slice tail
        return (x * 49993 + y * 6497 + 17) & 0xffff;
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 2)
            throw new IllegalArgumentException("usage: Prores4444RoundTrip <out.prores> <out.alpha16le>");

        int n = WIDTH * HEIGHT;
        int[][] samples = new int[][] { new int[n], new int[n], new int[n] };
        short[] alpha = new short[n];
        for (int y = 0; y < HEIGHT; y++) {
            for (int x = 0; x < WIDTH; x++) {
                int i = y * WIDTH + x;
                samples[0][i] = expectedY(x, y);
                samples[1][i] = expectedU(x, y);
                samples[2][i] = expectedV(x, y);
                alpha[i] = (short) expectedAlpha(x, y);
            }
        }

        Picture picture = Picture.fromPictureHiBD(PictureHiBD.createPictureWithDepth(WIDTH, HEIGHT, samples,
                ColorSpace.YUV444, 10));

        ProresEncoder encoder = new ProresEncoder(ProresEncoder.Profile.HQ, false);
        ByteBuffer encoded = encoder.encodeFrameWithAlpha(picture, alpha, ByteBuffer.allocate(n * 32 + 4096))
                .getData();

        byte[] frame = new byte[encoded.remaining()];
        encoded.duplicate().get(frame);
        DataOutputStream proresOut = new DataOutputStream(new FileOutputStream(args[0]));
        proresOut.write(frame);
        proresOut.close();

        int codedWidth = (WIDTH + 15) & ~15;
        int codedHeight = (HEIGHT + 15) & ~15;
        int codedSize = codedWidth * codedHeight;
        byte[][] target = new byte[][] { new byte[codedSize], new byte[codedSize], new byte[codedSize] };
        byte[][] lowBits = new byte[][] { new byte[codedSize], new byte[codedSize], new byte[codedSize] };
        short[] decodedAlpha = new short[codedSize];
        new ProresDecoder().decodeFrameWithAlpha(ByteBuffer.wrap(frame), target, lowBits, decodedAlpha);

        DataOutputStream alphaOut = new DataOutputStream(new FileOutputStream(args[1]));
        for (int y = 0; y < HEIGHT; y++)
            for (int x = 0; x < WIDTH; x++) {
                int v = decodedAlpha[y * codedWidth + x] & 0xffff;
                alphaOut.writeByte(v & 0xff);
                alphaOut.writeByte((v >> 8) & 0xff);
            }
        alphaOut.close();
    }
}
