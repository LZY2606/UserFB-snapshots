package org.jcodec.codecs.prores;
import static java.lang.Math.min;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_CHROMA_APCH;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_CHROMA_APCN;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_CHROMA_APCO;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_CHROMA_APCS;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_LUMA_APCH;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_LUMA_APCN;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_LUMA_APCO;
import static org.jcodec.codecs.prores.ProresConsts.QMAT_LUMA_APCS;
import static org.jcodec.codecs.prores.ProresConsts.dcCodebooks;
import static org.jcodec.codecs.prores.ProresConsts.firstDCCodebook;
import static org.jcodec.codecs.prores.ProresConsts.interlaced_scan;
import static org.jcodec.codecs.prores.ProresConsts.levCodebooks;
import static org.jcodec.codecs.prores.ProresConsts.progressive_scan;
import static org.jcodec.codecs.prores.ProresConsts.runCodebooks;
import static org.jcodec.common.dct.SimpleIDCT10Bit.fdctProres10;
import static org.jcodec.common.model.ColorSpace.YUV422;
import static org.jcodec.common.tools.MathUtil.log2;
import static org.jcodec.common.tools.MathUtil.sign;

import org.jcodec.common.VideoEncoder;
import org.jcodec.common.io.BitWriter;
import org.jcodec.common.io.NIOUtils;
import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.Rect;
import org.jcodec.common.tools.ImageOP;

import java.nio.ByteBuffer;

/**
 * 
 * This class is part of JCodec ( www.jcodec.org ) This software is distributed
 * under FreeBSD License
 * 
 * Apple ProRes encoder
 * 
 * @author The JCodec project
 * 
 */
public class ProresEncoder extends VideoEncoder {

    private static final int LOG_DEFAULT_SLICE_MB_WIDTH = 3;
    private static final int DEFAULT_SLICE_MB_WIDTH = 1 << LOG_DEFAULT_SLICE_MB_WIDTH;

    public final static class Profile {
        public final static Profile PROXY = new Profile("PROXY", QMAT_LUMA_APCO, QMAT_CHROMA_APCO, "apco", 1000, 4, 8);
        public final static Profile LT = new Profile("LT", QMAT_LUMA_APCS, QMAT_CHROMA_APCS, "apcs", 2100, 1, 9);
        public final static Profile STANDARD = new Profile("STANDARD", QMAT_LUMA_APCN, QMAT_CHROMA_APCN, "apcn", 3500,
                1, 6);
        public final static Profile HQ = new Profile("HQ", QMAT_LUMA_APCH, QMAT_CHROMA_APCH, "apch", 5400, 1, 6);

        private final static Profile[] _values = new Profile[] { PROXY, LT, STANDARD, HQ };

        public static Profile[] values() {
            return _values;
        }

        public static Profile valueOf(String name) {
            String nameU = name.toUpperCase();
            for (ProresEncoder.Profile profile2 : _values) {
                if (name.equals(nameU))
                    return profile2;
            }
            return null;
        }

        final String name;
        final int[] qmatLuma;
        final int[] qmatChroma;
        final public String fourcc;
        // Per 1024 pixels
        final int bitrate;
        final int firstQp;
        final int lastQp;

        private Profile(String name, int[] qmatLuma, int[] qmatChroma, String fourcc, int bitrate, int firstQp,
                int lastQp) {
            this.name = name;
            this.qmatLuma = qmatLuma;
            this.qmatChroma = qmatChroma;
            this.fourcc = fourcc;
            this.bitrate = bitrate;
            this.firstQp = firstQp;
            this.lastQp = lastQp;
        }

    };

    protected Profile profile;
    private int[][] scaledLuma;
    private int[][] scaledChroma;
    private boolean interlaced;

    public static ProresEncoder createProresEncoder(String profile, boolean interlaced) {
        return new ProresEncoder(profile == null ? ProresEncoder.Profile.HQ : ProresEncoder.Profile.valueOf(profile), interlaced);
    }

    public ProresEncoder(Profile profile, boolean interlaced) {
        this.profile = profile;
        scaledLuma = scaleQMat(profile.qmatLuma, 1, 16);
        scaledChroma = scaleQMat(profile.qmatChroma, 1, 16);
        this.interlaced = interlaced;
    }

    private int[][] scaleQMat(int[] qmatLuma, int start, int count) {
        int[][] result = new int[count][];
        for (int i = 0; i < count; i++) {
            result[i] = new int[qmatLuma.length];
            for (int j = 0; j < qmatLuma.length; j++)
                result[i][j] = qmatLuma[j] * (i + start);
        }
        return result;
    }

    public static final void writeCodeword(BitWriter writer, Codebook codebook, int val) {
        int firstExp = ((codebook.switchBits + 1) << codebook.riceOrder);
        if (val >= firstExp) {
            val -= firstExp;
            val += (1 << codebook.expOrder); // Offset to zero

            int exp = log2(val);
            int zeros = exp - codebook.expOrder + codebook.switchBits + 1;
            for (int i = 0; i < zeros; i++)
                writer.write1Bit(0);
            writer.write1Bit(1);
            writer.writeNBit(val, exp);

        } else if (codebook.riceOrder > 0) {
            for (int i = 0; i < (val >> codebook.riceOrder); i++)
                writer.write1Bit(0);
            writer.write1Bit(1);
            writer.writeNBit(val & ((1 << codebook.riceOrder) - 1), codebook.riceOrder);
        } else {
            for (int i = 0; i < val; i++)
                writer.write1Bit(0);
            writer.write1Bit(1);
        }
    }

    private static final int qScale(int[] qMat, int ind, int val) {
        return val / qMat[ind];
    }

    private static final int toGolumb(int val) {
        return (val << 1) ^ (val >> 31);
    }

    private static final int toGolumbSign(int val, int sign) {
        if (val == 0)
            return 0;
        return (val << 1) + sign;
    }

    private static final int diffSign(int val, int sign) {
        return (val >> 31) ^ sign;
    }

    public static final int getLevel(int val) {
        int sign = (val >> 31);
        return (val ^ sign) - sign;
    }

    static final void writeDCCoeffs(BitWriter bits, int[] qMat, int[] _in, int blocksPerSlice) {
        int prevDc = qScale(qMat, 0, _in[0] - 16384);
        writeCodeword(bits, firstDCCodebook, toGolumb(prevDc));

        int code = 5, sign = 0, idx = 64;
        for (int i = 1; i < blocksPerSlice; i++, idx += 64) {
            int newDc = qScale(qMat, 0, _in[idx] - 16384);
            int delta = newDc - prevDc;
            int newCode = toGolumbSign(getLevel(delta), diffSign(delta, sign));
            writeCodeword(bits, dcCodebooks[min(code, 6)], newCode);
            code = newCode;
            sign = delta >> 31;
            prevDc = newDc;
        }
    }

    static final void writeACCoeffs(BitWriter bits, int[] qMat, int[] _in, int blocksPerSlice, int[] scan,
            int maxCoeff) {
        int prevRun = 4;
        int prevLevel = 2;

        int run = 0;
        for (int i = 1; i < maxCoeff; i++) {
            int indp = scan[i];
            for (int j = 0; j < blocksPerSlice; j++) {
                int val = qScale(qMat, indp, _in[(j << 6) + indp]);
                if (val == 0)
                    run++;
                else {
                    writeCodeword(bits, runCodebooks[min(prevRun, 15)], run);
                    prevRun = run;
                    run = 0;
                    int level = getLevel(val);
                    writeCodeword(bits, levCodebooks[min(prevLevel, 9)], level - 1);
                    prevLevel = level;
                    bits.write1Bit(sign(val));
                }
            }
        }
    }

    static final void encodeOnePlane(BitWriter bits, int blocksPerSlice, int[] qMat, int[] scan, int[] _in) {

        writeDCCoeffs(bits, qMat, _in, blocksPerSlice);
        writeACCoeffs(bits, qMat, _in, blocksPerSlice, scan, 64);
    }

    //Wrong usage of Javascript keyword:in
    private void dctOnePlane(int blocksPerSlice, byte[] src, byte[] hibd, int[] dst) {
        for (int i = 0; i < src.length; i++) {
            dst[i] = ((src[i] + 128) << 2);
        }
        if (hibd != null) {
            for (int i = 0; i < src.length; i++) {
                dst[i] += hibd[i];
            }
        }

        for (int i = 0; i < blocksPerSlice; i++) {
            fdctProres10(dst, i << 6);
        }
    }

    protected int encodeSlice(ByteBuffer out, int[][] scaledLuma, int[][] scaledChroma, int[] scan, int sliceMbCount,
            int mbX, int mbY, Picture result, int prevQp, int mbWidth, int mbHeight, boolean unsafe, int vStep,
            int vOffset) {

        Picture striped = splitSlice(result, mbX, mbY, sliceMbCount, unsafe, vStep, vOffset);
        int[][] ac = new int[][] { new int[sliceMbCount << 8], new int[sliceMbCount << 7], new int[sliceMbCount << 7] };
        byte[][] data = striped.getData();
        byte[][] lowBits = striped.getLowBits();
        dctOnePlane(sliceMbCount << 2, data[0], lowBits == null ? null : lowBits[0], ac[0]);
        dctOnePlane(sliceMbCount << 1, data[1], lowBits == null ? null : lowBits[1], ac[1]);
        dctOnePlane(sliceMbCount << 1, data[2], lowBits == null ? null : lowBits[2], ac[2]);

        int est = (sliceMbCount >> 2) * profile.bitrate;
        int low = est - (est >> 3); // 12% bitrate fluctuation
        int high = est + (est >> 3);

        int qp = prevQp;

        out.put((byte) (6 << 3)); // hdr size
        ByteBuffer fork = out.duplicate();
        NIOUtils.skip(out, 5);
        int rem = out.position();
        int[] sizes = new int[3];
        encodeSliceData(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, sliceMbCount, ac, qp, sizes);
        if (bits(sizes) > high && qp < profile.lastQp) {
            do {
                ++qp;
                out.position(rem);
                encodeSliceData(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, sliceMbCount, ac, qp, sizes);
            } while (bits(sizes) > high && qp < profile.lastQp);
        } else if (bits(sizes) < low && qp > profile.firstQp) {
            do {
                --qp;
                out.position(rem);
                encodeSliceData(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, sliceMbCount, ac, qp, sizes);
            } while (bits(sizes) < low && qp > profile.firstQp);
        }

        fork.put((byte) qp);
        fork.putShort((short) sizes[0]);
        fork.putShort((short) sizes[1]);

        return qp;
    }

    static final int bits(int[] sizes) {
        return sizes[0] + sizes[1] + sizes[2] << 3;
    }

    protected static final void encodeSliceData(ByteBuffer out, int[] qmatLuma, int[] qmatChroma, int[] scan,
            int sliceMbCount, int[][] ac, int qp, int[] sizes) {

        sizes[0] = onePlane(out, sliceMbCount << 2, qmatLuma, scan, ac[0]);
        sizes[1] = onePlane(out, sliceMbCount << 1, qmatChroma, scan, ac[1]);
        sizes[2] = onePlane(out, sliceMbCount << 1, qmatChroma, scan, ac[2]);
    }

    static final int onePlane(ByteBuffer out, int blocksPerSlice, int[] qmatLuma, int[] scan, int[] data) {
        int rem = out.position();
        BitWriter bits = new BitWriter(out);
        encodeOnePlane(bits, blocksPerSlice, qmatLuma, scan, data);
        bits.flush();
        return out.position() - rem;
    }

    protected void encodePicture(ByteBuffer out, int[][] scaledLuma, int[][] scaledChroma, int[] scan,
            Picture picture, int vStep, int vOffset) {

        int mbWidth = (picture.getWidth() + 15) >> 4;
        int shift = 4 + vStep;
        int round = (1 << shift) - 1;
        int mbHeight = (picture.getHeight() + round) >> shift;
        int qp = profile.firstQp;

        int nSlices = calcNSlices(mbWidth, mbHeight);
        writePictureHeader(LOG_DEFAULT_SLICE_MB_WIDTH, nSlices, out);
        ByteBuffer fork = out.duplicate();
        NIOUtils.skip(out, nSlices << 1);

        int i = 0;
        int[] total = new int[nSlices];
        for (int mbY = 0; mbY < mbHeight; mbY++) {
            int mbX = 0;
            int sliceMbCount = DEFAULT_SLICE_MB_WIDTH;
            while (mbX < mbWidth) {
                while (mbWidth - mbX < sliceMbCount)
                    sliceMbCount >>= 1;

                int sliceStart = out.position();
                boolean unsafeBottom = (picture.getHeight() % 16) != 0 && mbY == mbHeight - 1;
                boolean unsafeRight = (picture.getWidth() % 16) != 0 && mbX + sliceMbCount == mbWidth;
                qp = encodeSlice(out, scaledLuma, scaledChroma, scan, sliceMbCount, mbX, mbY, picture, qp, mbWidth,
                        mbHeight, unsafeBottom || unsafeRight, vStep, vOffset);
                fork.putShort((short) (out.position() - sliceStart));
                total[i++] = (short) (out.position() - sliceStart);

                mbX += sliceMbCount;
            }
        }
    }

    public static void writePictureHeader(int logDefaultSliceMbWidth, int nSlices, ByteBuffer out) {
        int headerLen = 8;
        out.put((byte) (headerLen << 3));
        out.putInt(0);
        out.putShort((short) nSlices);
        out.put((byte) (logDefaultSliceMbWidth << 4));
    }

    private int calcNSlices(int mbWidth, int mbHeight) {
        int nSlices = mbWidth >> LOG_DEFAULT_SLICE_MB_WIDTH;
        for (int i = 0; i < LOG_DEFAULT_SLICE_MB_WIDTH; i++) {
            nSlices += (mbWidth >> i) & 0x1;
        }
        return nSlices * mbHeight;
    }

    private Picture splitSlice(Picture result, int mbX, int mbY, int sliceMbCount, boolean unsafe, int vStep,
            int vOffset) {
        Picture out = Picture.createCroppedHiBD(sliceMbCount << 4, 16, result.getLowBitsNum(), YUV422, null);
        if (unsafe) {
            int mbHeightPix = 16 << vStep;
            Picture filled = Picture.create(sliceMbCount << 4, mbHeightPix, YUV422);
            ImageOP.subImageWithFillPic8(result, filled,
                    new Rect(mbX << 4, mbY << (4 + vStep), sliceMbCount << 4, mbHeightPix));

            split(filled, out, 0, 0, sliceMbCount, vStep, vOffset);
        } else {
            split(result, out, mbX, mbY, sliceMbCount, vStep, vOffset);
        }

        return out;
    }

    //Wrong usage of Javascript keyword:in
    private void split(Picture src, Picture dst, int mbX, int mbY, int sliceMbCount, int vStep, int vOffset) {
        byte[][] inData = src.getData();
        byte[][] inhbdData = src.getLowBits();
        
        byte[][] outData = dst.getData();
        byte[][] outhbdData = dst.getLowBits();

        doSplit(inData[0], outData[0], src.getPlaneWidth(0), mbX, mbY, sliceMbCount, 0, vStep, vOffset);
        doSplit(inData[1], outData[1], src.getPlaneWidth(1), mbX, mbY, sliceMbCount, 1, vStep, vOffset);
        doSplit(inData[2], outData[2], src.getPlaneWidth(2), mbX, mbY, sliceMbCount, 1, vStep, vOffset);
        
        if (src.getLowBits() != null) {
            doSplit(inhbdData[0], outhbdData[0], src.getPlaneWidth(0), mbX, mbY, sliceMbCount, 0, vStep, vOffset);
            doSplit(inhbdData[1], outhbdData[1], src.getPlaneWidth(1), mbX, mbY, sliceMbCount, 1, vStep, vOffset);
            doSplit(inhbdData[2], outhbdData[2], src.getPlaneWidth(2), mbX, mbY, sliceMbCount, 1, vStep, vOffset);
        }
    }

    private void doSplit(byte[] _in, byte[] out, int stride, int mbX, int mbY, int sliceMbCount, int chroma, int vStep,
            int vOffset) {
        int outOff = 0;
        int off = (mbY << 4) * (stride << vStep) + (mbX << (4 - chroma)) + stride * vOffset;
        stride <<= vStep;

        for (int i = 0; i < sliceMbCount; i++) {
            splitBlock(_in, stride, off, out, outOff);
            splitBlock(_in, stride, off + (stride << 3), out, outOff + (128 >> chroma));

            if (chroma == 0) {
                splitBlock(_in, stride, off + 8, out, outOff + 64);
                splitBlock(_in, stride, off + (stride << 3) + 8, out, outOff + 192);
            }

            outOff += (256 >> chroma);
            off += (16 >> chroma);
        }
    }

    private void splitBlock(byte[] y, int stride, int off, byte[] out, int outOff) {
        for (int i = 0; i < 8; i++) {
            for (int j = 0; j < 8; j++)
                out[outOff++] = y[off++];
            off += stride - 8;
        }
    }

    @Override
    public EncodedFrame encodeFrame(Picture pic, ByteBuffer buffer) {
        ByteBuffer out = buffer.duplicate();
        ByteBuffer fork = out.duplicate();

        int[] scan = interlaced ? interlaced_scan : progressive_scan;
        writeFrameHeader(out, new ProresConsts.FrameHeader(0, pic.getCroppedWidth(), pic.getCroppedHeight(),
                interlaced ? 1 : 0, true, scan, profile.qmatLuma, profile.qmatChroma, 2));

        encodePicture(out, scaledLuma, scaledChroma, scan, pic, interlaced ? 1 : 0, 0);
        if (interlaced)
            encodePicture(out, scaledLuma, scaledChroma, scan, pic, interlaced ? 1 : 0, 1);
        out.flip();
        fork.putInt(out.remaining());

        return new EncodedFrame(out, true);
    }

    /**
     * Encodes a progressive, 4:4:4 ProRes frame with a separate, lossless
     * 16-bit alpha plane.
     *
     * The picture must use {@link ColorSpace#YUV444}; the high bytes and the
     * two low bits follow the regular {@link Picture} high bit depth
     * representation. Alpha samples are laid out row by row using the picture
     * storage width and are interpreted as unsigned 0..65535.
     *
     * @param picture source 4:4:4 picture, not modified
     * @param alpha16 alpha plane in the picture storage layout, not modified
     * @param output destination buffer
     * @return the encoded icpf frame
     */
    public EncodedFrame encodeFrameWithAlpha(Picture picture, short[] alpha16, ByteBuffer output) {
        return encodeFrameWithAlphaDepth(picture, alpha16, output, 2);
    }

    EncodedFrame encodeFrameWithAlphaDepth(Picture picture, short[] alpha16, ByteBuffer output, int alphaInfo) {
        if (alphaInfo != 1 && alphaInfo != 2)
            throw new IllegalArgumentException("Unsupported alpha depth");
        if (interlaced)
            throw new IllegalArgumentException("Alpha encoding only supports progressive frames");
        if (output == null)
            throw new IllegalArgumentException("Output buffer is null");
        if (picture == null || picture.getColor() != ColorSpace.YUV444)
            throw new IllegalArgumentException("A YUV444 picture is required");

        int width = picture.getWidth();
        int height = picture.getHeight();
        int croppedWidth = picture.getCroppedWidth();
        int croppedHeight = picture.getCroppedHeight();
        if (width <= 0 || height <= 0 || croppedWidth <= 0 || croppedHeight <= 0)
            throw new IllegalArgumentException("Invalid picture dimensions");
        if (croppedWidth > width || croppedHeight > height)
            throw new IllegalArgumentException("Cropped dimensions exceed picture storage");
        if (((width + 15) >> 4) != ((croppedWidth + 15) >> 4)
                || ((height + 15) >> 4) != ((croppedHeight + 15) >> 4))
            throw new IllegalArgumentException("Picture storage and display dimensions must round to the same macroblock grid");

        byte[][] data = picture.getData();
        byte[][] lowBits = picture.getLowBits();
        int planeSize = width * height;
        if (data == null || data.length < 3)
            throw new IllegalArgumentException("YUV444 picture must have three planes");
        for (int i = 0; i < 3; i++) {
            if (data[i] == null || data[i].length < planeSize)
                throw new IllegalArgumentException("Missing or short picture plane " + i);
        }
        if (lowBits != null) {
            if (lowBits.length < 3)
                throw new IllegalArgumentException("YUV444 picture must have three low bit planes");
            for (int i = 0; i < 3; i++) {
                if (lowBits[i] == null || lowBits[i].length < planeSize)
                    throw new IllegalArgumentException("Missing or short low bit plane " + i);
            }
        }
        if (alpha16 == null || alpha16.length < planeSize)
            throw new IllegalArgumentException("Alpha plane is null or shorter than the picture storage");

        ByteBuffer out = output.duplicate();
        ByteBuffer fork = out.duplicate();

        int[] scan = progressive_scan;
        ProresConsts.FrameHeader header = new ProresConsts.FrameHeader(0, croppedWidth, croppedHeight, 0, true, scan,
                profile.qmatLuma, profile.qmatChroma, 3);
        header.alphaInfo = alphaInfo;
        header.version = 1;
        writeFrameHeader(out, header);

        encodePicture444WithAlpha(out, scaledLuma, scaledChroma, scan, picture, alpha16, width, height, croppedWidth,
                croppedHeight, alphaInfo);

        out.flip();
        fork.putInt(out.remaining());
        return new EncodedFrame(out, true);
    }

    private void encodePicture444WithAlpha(ByteBuffer out, int[][] scaledLuma, int[][] scaledChroma, int[] scan,
            Picture picture, short[] alpha16, int storageWidth, int storageHeight, int displayWidth, int displayHeight,
            int alphaInfo) {

        int mbWidth = (displayWidth + 15) >> 4;
        int mbHeight = (displayHeight + 15) >> 4;
        int qp = profile.firstQp;

        int nSlices = calcNSlices(mbWidth, mbHeight);
        writePictureHeader(LOG_DEFAULT_SLICE_MB_WIDTH, nSlices, out);
        ByteBuffer fork = out.duplicate();
        NIOUtils.skip(out, nSlices << 1);

        int i = 0;
        for (int mbY = 0; mbY < mbHeight; mbY++) {
            int mbX = 0;
            int sliceMbCount = DEFAULT_SLICE_MB_WIDTH;
            while (mbX < mbWidth) {
                while (mbWidth - mbX < sliceMbCount)
                    sliceMbCount >>= 1;

                int sliceStart = out.position();
                qp = encodeSlice444(out, scaledLuma, scaledChroma, scan, sliceMbCount, mbX, mbY, picture, alpha16,
                        storageWidth, storageHeight, displayWidth, displayHeight, alphaInfo, qp);
                int sliceSize = out.position() - sliceStart;
                if (sliceSize > 0xffff)
                    throw new IllegalArgumentException("Slice size exceeds 16-bit field: " + sliceSize);
                fork.putShort((short) sliceSize);

                mbX += sliceMbCount;
                i++;
            }
        }
    }

    private int encodeSlice444(ByteBuffer out, int[][] scaledLuma, int[][] scaledChroma, int[] scan, int sliceMbCount,
            int mbX, int mbY, Picture picture, short[] alpha16, int storageWidth, int storageHeight, int displayWidth,
            int displayHeight, int alphaInfo, int prevQp) {

        Picture striped = fillSlice444(picture, mbX, mbY, sliceMbCount, storageWidth, storageHeight, displayWidth,
                displayHeight);
        byte[][] data = striped.getData();
        byte[][] lowBits = striped.getLowBits();
        int blocks = sliceMbCount << 2;
        int[][] ac = new int[][] { new int[blocks << 6], new int[blocks << 6], new int[blocks << 6] };
        int rectW = sliceMbCount << 4;
        dct444Plane(data[0], lowBits == null ? null : lowBits[0], blocks, rectW, false, ac[0]);
        dct444Plane(data[1], lowBits == null ? null : lowBits[1], blocks, rectW, true, ac[1]);
        dct444Plane(data[2], lowBits == null ? null : lowBits[2], blocks, rectW, true, ac[2]);

        int est = (sliceMbCount >> 2) * profile.bitrate;
        int low = est - (est >> 3);
        int high = est + (est >> 3);
        int qp = prevQp;

        int hdrSize = 8;
        out.put((byte) (hdrSize << 3));
        ByteBuffer fork = out.duplicate();
        NIOUtils.skip(out, hdrSize - 1);
        int rem = out.position();
        int[] sizes = new int[3];
        encodeSliceData444(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, blocks, ac, sizes);
        if (bits(sizes) > high && qp < profile.lastQp) {
            do {
                ++qp;
                out.position(rem);
                encodeSliceData444(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, blocks, ac, sizes);
            } while (bits(sizes) > high && qp < profile.lastQp);
        } else if (bits(sizes) < low && qp > profile.firstQp) {
            do {
                --qp;
                out.position(rem);
                encodeSliceData444(out, scaledLuma[qp - 1], scaledChroma[qp - 1], scan, blocks, ac, sizes);
            } while (bits(sizes) < low && qp > profile.firstQp);
        }

        for (int i = 0; i < 3; i++) {
            if (sizes[i] > 0xffff)
                throw new IllegalArgumentException("Plane size exceeds 16-bit field: " + sizes[i]);
        }

        writeAlphaPlane(out, alpha16, sliceMbCount << 4, 16, mbX << 4, mbY << 4, storageWidth, storageHeight,
                displayWidth, displayHeight, alphaInfo == 2 ? 16 : 8);

        fork.put((byte) qp);
        fork.putShort((short) sizes[0]);
        fork.putShort((short) sizes[1]);
        fork.putShort((short) sizes[2]);

        return qp;
    }

    static final void encodeSliceData444(ByteBuffer out, int[] qmatLuma, int[] qmatChroma, int[] scan, int blocks,
            int[][] ac, int[] sizes) {
        sizes[0] = onePlane(out, blocks, qmatLuma, scan, ac[0]);
        sizes[1] = onePlane(out, blocks, qmatChroma, scan, ac[1]);
        sizes[2] = onePlane(out, blocks, qmatChroma, scan, ac[2]);
    }

    /**
     * Gathers the blocks of one 4:4:4 plane for a slice and runs the 10-bit
     * DCT over them. Chroma blocks use the ProRes TL, BL, TR, BR order; luma
     * keeps the existing TL, TR, BL, BR order.
     */
    private void dct444Plane(byte[] src, byte[] hibd, int blocks, int stride, boolean chromaOrder, int[] dst) {
        for (int b = 0; b < blocks; b++) {
            int mb = b >> 2;
            int sub = b & 3;
            int bx, by;
            if (chromaOrder) {
                // ProRes 4:4:4 chroma is serialized as TL, BL, TR, BR
                bx = sub < 2 ? 0 : 8;
                by = (sub & 1) == 0 ? 0 : 8;
            } else {
                // luma raster order TL, TR, BL, BR
                bx = (sub & 1) == 0 ? 0 : 8;
                by = sub < 2 ? 0 : 8;
            }
            int off = (by * stride) + mb * 16 + bx;
            int dstOff = b << 6;
            for (int i = 0; i < 8; i++) {
                for (int j = 0; j < 8; j++) {
                    int v = ((src[off + j] + 128) << 2);
                    if (hibd != null)
                        v += hibd[off + j];
                    dst[dstOff++] = v;
                }
                off += stride;
            }
        }
        for (int b = 0; b < blocks; b++)
            fdctProres10(dst, b << 6);
    }

    private Picture fillSlice444(Picture picture, int mbX, int mbY, int sliceMbCount, int storageWidth,
            int storageHeight, int displayWidth, int displayHeight) {
        int rectW = sliceMbCount << 4;
        Picture out = Picture.createCroppedHiBD(rectW, 16, picture.getLowBitsNum(), ColorSpace.YUV444, null);
        int x0 = mbX << 4;
        int y0 = mbY << 4;
        for (int pl = 0; pl < 3; pl++) {
            byte[] dst = out.getPlaneData(pl);
            byte[] dstLow = out.getLowBits() == null ? null : out.getLowBits()[pl];
            byte[] src = picture.getPlaneData(pl);
            byte[] srcLow = picture.getLowBits() == null ? null : picture.getLowBits()[pl];
            for (int y = 0; y < 16; y++) {
                int sy = Math.min(y0 + y, displayHeight - 1);
                int dstOff = y * rectW;
                int srcOff = sy * storageWidth;
                for (int x = 0; x < rectW; x++) {
                    int sx = Math.min(x0 + x, displayWidth - 1);
                    dst[dstOff + x] = src[srcOff + sx];
                    if (dstLow != null)
                        dstLow[dstOff + x] = srcLow[srcOff + sx];
                }
            }
        }
        return out;
    }

    /**
     * Encodes the alpha samples of one slice rectangle in raster scan order
     * using ProRes differential and run codes. Samples are replicated at the
     * right and bottom edges. The predictor restarts at 65535 for every slice.
     * Source data is never modified.
     */
    private static void writeAlphaPlane(ByteBuffer out, short[] alpha16, int rectW, int rectH, int x0, int y0,
            int storageWidth, int storageHeight, int displayWidth, int displayHeight, int depth) {
        BitWriter bits = new BitWriter(out);
        int mask = (1 << depth) - 1;
        int prev = mask;
        int deltaBits = depth == 16 ? 16 : 8;
        int run = 0;
        boolean first = true;
        boolean pendingDelta = false;
        for (int y = 0; y < rectH; y++) {
            int sy = Math.min(y0 + y, displayHeight - 1);
            int row = sy * storageWidth;
            for (int x = 0; x < rectW; x++) {
                int sx = Math.min(x0 + x, displayWidth - 1);
                int val = alpha16[row + sx] & mask;
                if (first) {
                    // The first sample is a bare differential value.
                    writeAlphaDelta(bits, val - prev, deltaBits);
                    prev = val;
                    first = false;
                } else if (pendingDelta) {
                    // A flushed run is always followed by a delta; the decoder
                    // does not read a control bit in between.
                    writeAlphaDelta(bits, val - prev, deltaBits);
                    prev = val;
                    pendingDelta = false;
                } else if (val == prev) {
                    run++;
                    // A single run code carries at most 2047 samples. When the
                    // limit is reached, flush the run; the next real sample is
                    // then emitted as a delta, which keeps the stream aligned.
                    if (run == 2047) {
                        writeAlphaRun(bits, run);
                        run = 0;
                        pendingDelta = true;
                    }
                } else {
                    writeAlphaRun(bits, run);
                    run = 0;
                    writeAlphaDelta(bits, val - prev, deltaBits);
                    prev = val;
                }
            }
        }
        if (run > 0)
            writeAlphaRun(bits, run);
        bits.flush();
    }

    static final void writeAlphaDelta(BitWriter bits, int delta, int depth) {
        int mask = (1 << depth) - 1;
        int d = delta & mask;
        if (d >= (1 << (depth - 1)))
            d -= (1 << depth);
        int mag = getLevel(d);
        int shortBits = depth == 16 ? 7 : 4;
        int maxShort = (1 << shortBits) >> 1;
        if (mag == 0 || mag > maxShort) {
            bits.write1Bit(1);
            bits.writeNBit(delta & mask, depth);
        } else {
            bits.write1Bit(0);
            bits.writeNBit(((mag - 1) << 1) | (d < 0 ? 1 : 0), shortBits);
        }
    }

    static final void writeAlphaRun(BitWriter bits, int run) {
        if (run == 0) {
            bits.write1Bit(1);
        } else {
            bits.write1Bit(0);
            if (run < 16) {
                bits.writeNBit(run, 4);
            } else {
                bits.writeNBit(0, 4);
                bits.writeNBit(run, 11);
            }
        }
    }

    public static void writeFrameHeader(ByteBuffer outp, ProresConsts.FrameHeader header) {

        short headerSize = 148;
        outp.putInt(headerSize + 8 + header.payloadSize);
        outp.put(new byte[] { 'i', 'c', 'p', 'f' });

        outp.putShort(headerSize); // header size
        outp.putShort((short) header.version);

        outp.put(new byte[] { 'a', 'p', 'l', '0' });

        outp.putShort((short) header.width);
        outp.putShort((short) header.height);

        int chromaType = header.chromaType;
        outp.put((byte) ((chromaType << 6) | (header.frameType == 0 ? 0x03 : 0x07))); // {frame,field}{chroma}

        // reserved, colour primaries, transfer, matrix, pixel format, reserved
        // The alpha info is carried in the low nibble. Frames without alpha
        // keep the historical 0x20 byte so existing outputs stay unchanged.
        int pixFmt = header.alphaInfo != 0 ? (header.alphaInfo & 0xf) : 0x20;
        outp.put(new byte[] { 0, 2, 2, 6, (byte) pixFmt, 0 });

        outp.put((byte) 3); // flags2
        writeQMat(outp, header.qMatLuma);
        writeQMat(outp, header.qMatChroma);
    }

    static final void writeQMat(ByteBuffer out, int[] qmat) {
        for (int i = 0; i < 64; i++)
            out.put((byte) qmat[i]);
    }

    @Override
    public ColorSpace[] getSupportedColorSpaces() {
        return new ColorSpace[] { ColorSpace.YUV422 };
    }

    @Override
    public int estimateBufferSize(Picture frame) {
        return (3 * frame.getWidth() * frame.getHeight()) / 2;
    }

    @Override
    public void finish() {
        // TODO Auto-generated method stub
        
    }
}