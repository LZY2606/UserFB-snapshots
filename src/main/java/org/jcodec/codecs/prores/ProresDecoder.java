package org.jcodec.codecs.prores;
import static java.lang.Math.min;
import static java.util.Arrays.fill;
import static org.jcodec.codecs.prores.ProresConsts.dcCodebooks;
import static org.jcodec.codecs.prores.ProresConsts.firstDCCodebook;
import static org.jcodec.codecs.prores.ProresConsts.interlaced_scan;
import static org.jcodec.codecs.prores.ProresConsts.levCodebooks;
import static org.jcodec.codecs.prores.ProresConsts.progressive_scan;
import static org.jcodec.codecs.prores.ProresConsts.runCodebooks;
import static org.jcodec.common.dct.SimpleIDCT10Bit.idct10;
import static org.jcodec.common.tools.MathUtil.log2;
import static org.jcodec.common.tools.MathUtil.toSigned;

import java.nio.ByteBuffer;

import org.jcodec.codecs.prores.ProresConsts.FrameHeader;
import org.jcodec.codecs.prores.ProresConsts.PictureHeader;
import org.jcodec.common.UsedViaReflection;
import org.jcodec.common.VideoCodecMeta;
import org.jcodec.common.VideoDecoder;
import org.jcodec.common.io.BitReader;
import org.jcodec.common.io.NIOUtils;
import org.jcodec.common.logging.Logger;
import org.jcodec.common.model.ColorSpace;
import org.jcodec.common.model.Picture;
import org.jcodec.common.model.Rect;
import org.jcodec.common.model.Size;
import org.jcodec.common.tools.MathUtil;
import org.jcodec.platform.Platform;

/**
 * 
 * This class is part of JCodec ( www.jcodec.org ) This software is distributed
 * under FreeBSD License
 * 
 * Decoder for Apple ProRes format
 * 
 * As posted at http://git.videolan.org/?p=ffmpeg.git;a=commitdiff;h=5554d
 * e13b29b9bb812ee5cfd606349873ddf0945
 * 
 * @author The JCodec project
 * 
 */
public class ProresDecoder extends VideoDecoder {

    public ProresDecoder() {
    }

    static final int[] table = new int[] { 8, 7, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
            3, 3, 3, 3, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
            2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
            1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

    static final int[] mask = new int[] { 0, 0, 0, 0, 0, 0, 0, 0, -1 };

    public static final int nZeros(int check16Bit) {
        int low = table[check16Bit & 0xff];
        check16Bit >>= 8;
        int high = table[check16Bit];

        return high + (mask[high] & low);
    }

    public static final int readCodeword(BitReader reader, Codebook codebook) {
        int q = nZeros(reader.check16Bits());
        reader.skipFast(q + 1);

        if (q > codebook.switchBits) {
            int bits = codebook.golombBits + q;
            if (bits > 16)
                Logger.error("Broken prores slice");
            return ((1 << bits) | reader.readFast16(bits)) - codebook.golombOffset;
        } else if (codebook.riceOrder > 0)
            return (q << codebook.riceOrder) | reader.readFast16(codebook.riceOrder);
        else
            return q;
    }

    public static final int golumbToSigned(int val) {
        return (val >> 1) ^ golumbSign(val);
    }

    public static final int golumbSign(int val) {
        return -(val & 1);
    }

    public static final void readDCCoeffs(BitReader bits, int[] qMat, int[] out, int blocksPerSlice, int blkSize) {
        int c = readCodeword(bits, firstDCCodebook);
        if (c < 0) {
            return;
            // throw new RuntimeException("DC tex damaged");
        }
        int prevDc = golumbToSigned(c);
        out[0] = 4096 + qScale(qMat, 0, prevDc);

        int code = 5, sign = 0, idx = blkSize;
        for (int i = 1; i < blocksPerSlice; i++, idx += blkSize) {
            code = readCodeword(bits, dcCodebooks[min(code, 6)]);
            if (code < 0) {
                return;
                // throw new RuntimeException("DC tex damaged");
            }

            if (code != 0)
                sign ^= golumbSign(code);
            else
                sign = 0;

            prevDc += toSigned((code + 1) >> 1, sign);
            out[idx] = 4096 + qScale(qMat, 0, prevDc);
        }
    }

    protected static final void readACCoeffs(BitReader bits, int[] qMat, int[] out, int blocksPerSlice, int[] scan,
            int max, int log2blkSize) {
        int run = 4;
        int level = 2;

        int blockMask = blocksPerSlice - 1; // since blocksPerSlice is 1 << n
        int log2BlocksPerSlice = log2(blocksPerSlice);
        int maxCoeffs = 64 << log2BlocksPerSlice;

        int pos = blockMask;
        while (bits.remaining() > 32 || bits.checkAllBits() != 0) {
            run = readCodeword(bits, runCodebooks[min(run, 15)]);
            if (run < 0 || run >= maxCoeffs - pos - 1) {
                return;
                // throw new RuntimeException("AC tex damaged, RUN");
            }
            pos += run + 1;

            level = readCodeword(bits, levCodebooks[min(level, 9)]) + 1;
            if (level < 0 || level > 65535) {
                return;
                // throw new RuntimeException("DC tex damaged, LEV");
            }
            int sign = -bits.read1Bit();
            int ind = pos >> log2BlocksPerSlice;
            if (ind >= max)
                break;
            out[((pos & blockMask) << log2blkSize) + scan[ind]] = qScale(qMat, ind, toSigned(level, sign));
        }
    }

    private static final int qScale(int[] qMat, int ind, int val) {
        return ((val * qMat[ind]) >> 2);
    }

    protected void decodeOnePlane(BitReader bits, int blocksPerSlice, int[] out, int[] qMat, int[] scan, int mbX,
            int mbY, int plane) {
        try {
            readDCCoeffs(bits, qMat, out, blocksPerSlice, 64);
            readACCoeffs(bits, qMat, out, blocksPerSlice, scan, 64, 6);
        } catch (RuntimeException e) {
            System.err.println("Suppressing slice error at [" + mbX + ", " + mbY + "].");
        }

        for (int i = 0; i < blocksPerSlice; i++) {
            idct10(out, i << 6);
        }
    }
    
    public Picture decodeFrame(ByteBuffer data, byte[][] target) {
        return decodeFrameHiBD(data, target, null);
    }
    
    public Picture decodeFrameHiBD(ByteBuffer data, byte[][] target, byte[][] lowBits) {
        FrameHeader fh = readFrameHeader(data);

        int codedWidth = (fh.width + 15) & ~0xf;
        int codedHeight = (fh.height + 15) & ~0xf;

        int lumaSize = codedWidth * codedHeight;
        int chromaSize = lumaSize >> (3 - fh.chromaType);

        if (target == null || target[0].length < lumaSize || target[1].length < chromaSize
                || target[2].length < chromaSize) {
            throw new RuntimeException("Provided output picture won't fit into provided buffer");
        }

        if (fh.frameType == 0) {
            decodePicture(data, target, lowBits, codedWidth, codedHeight, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma, fh.scan, 0,
                    fh.chromaType);
        } else {
            decodePicture(data, target, lowBits, codedWidth, codedHeight >> 1, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma, fh.scan,
                    fh.topFieldFirst ? 1 : 2, fh.chromaType);

            decodePicture(data, target, lowBits, codedWidth, codedHeight >> 1, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma, fh.scan,
                    fh.topFieldFirst ? 2 : 1, fh.chromaType);
        }
        
        ColorSpace color = fh.chromaType == 2 ? ColorSpace.YUV422 : ColorSpace.YUV444;

        return new Picture(codedWidth, codedHeight, target, lowBits, color, lowBits == null ? 0 : 2, new Rect(0,
                0, fh.width & color.getWidthMask(), fh.height & color.getHeightMask()));
    }

    /**
     * Decodes a progressive ProRes frame, restoring the full 16-bit alpha plane.
     *
     * 4:4:4 frames (chroma_type 3) recover four full-resolution chroma blocks per
     * macroblock in wire order TL, BL, TR, BR. Alpha is either 8-bit (alpha_info
     * 1, expanded by 257) or 16-bit (alpha_info 2, returned as is). Frames
     * without alpha get a fully opaque (65535) plane. Interlaced input is
     * rejected; the legacy entry points keep their interlaced behavior.
     */
    public Picture decodeFrameWithAlpha(ByteBuffer data, byte[][] target, byte[][] lowBits, short[] alpha16) {
        FrameHeader fh = readFrameHeader(data);
        if (fh.frameType != 0)
            throw new IllegalArgumentException("Interlaced ProRes 4444 frames are not supported");
        if (fh.chromaType != 2 && fh.chromaType != 3)
            throw new IllegalArgumentException("Unsupported chroma type " + fh.chromaType);

        int codedWidth = (fh.width + 15) & ~0xf;
        int codedHeight = (fh.height + 15) & ~0xf;
        int lumaSize = codedWidth * codedHeight;
        int chromaSize = lumaSize >> (3 - fh.chromaType);

        if (target == null || target.length < 3 || target[0] == null || target[1] == null || target[2] == null
                || target[0].length < lumaSize || target[1].length < chromaSize || target[2].length < chromaSize) {
            throw new IllegalArgumentException("Provided output picture won't fit into provided buffer");
        }
        if (lowBits != null
                && (lowBits.length < 3 || lowBits[0] == null || lowBits[1] == null || lowBits[2] == null
                        || lowBits[0].length < lumaSize || lowBits[1].length < chromaSize
                        || lowBits[2].length < chromaSize)) {
            throw new IllegalArgumentException("Provided low-bit picture won't fit into provided buffer");
        }
        if (alpha16 == null || alpha16.length < lumaSize)
            throw new IllegalArgumentException("Alpha buffer must hold the full coded frame");

        if (fh.chromaType == 2) {
            decodePicture(data, target, lowBits, codedWidth, codedHeight, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma,
                    fh.scan, 0, fh.chromaType);
            fill(alpha16, 0, lumaSize, (short) 65535);
        } else {
            decodePicture444(data, target, lowBits, alpha16, codedWidth, codedHeight, fh.qMatLuma, fh.qMatChroma,
                    fh.scan, fh.alphaInfo);
        }

        ColorSpace color = fh.chromaType == 2 ? ColorSpace.YUV422 : ColorSpace.YUV444;
        return new Picture(codedWidth, codedHeight, target, lowBits, color, lowBits == null ? 0 : 2, new Rect(0, 0,
                fh.width & color.getWidthMask(), fh.height & color.getHeightMask()));
    }

    private void decodePicture444(ByteBuffer data, byte[][] result, byte[][] lowBits, short[] alpha16, int codedWidth,
            int codedHeight, int[] qMatLuma, int[] qMatChroma, int[] scan, int alphaInfo) {
        ProresConsts.PictureHeader ph = readPictureHeader(data);

        int mbWidth = codedWidth >> 4;
        int mbHeight = codedHeight >> 4;
        int mbX = 0, mbY = 0;
        int sliceMbCount = 1 << ph.log2SliceMbWidth;
        for (int i = 0; i < ph.sliceSizes.length; i++) {

            if (mbY >= mbHeight)
                throw new IllegalArgumentException("Slice table exceeds the picture");
            while (mbWidth - mbX < sliceMbCount)
                sliceMbCount >>= 1;

            int sliceSize = ph.sliceSizes[i] & 0xffff;
            if (sliceSize <= 0 || sliceSize > data.remaining())
                throw new IllegalArgumentException("Damaged ProRes slice size " + sliceSize);
            ByteBuffer slice = NIOUtils.read(data, sliceSize);

            decodeSlice444(slice, sliceSize, qMatLuma, qMatChroma, scan, sliceMbCount, mbX, mbY, result, lowBits,
                    codedWidth, alphaInfo, alpha16);

            mbX += sliceMbCount;
            if (mbX == mbWidth) {
                sliceMbCount = 1 << ph.log2SliceMbWidth;
                mbX = 0;
                mbY++;
            }
        }
        if (mbY != mbHeight)
            throw new IllegalArgumentException("Slice table does not cover the picture");
    }

    private void decodeSlice444(ByteBuffer data, int sliceSize, int[] qMatLuma, int[] qMatChroma, int[] scan,
            int sliceMbCount, int mbX, int mbY, byte[][] result, byte[][] lowBits, int lumaStride, int alphaInfo,
            short[] alpha16) {

        int hdrSize = (data.get() & 0xff) >> 3;
        if (hdrSize != 6 && hdrSize != 8)
            throw new IllegalArgumentException("Damaged ProRes slice header");
        int qScale = clip(data.get() & 0xff, 1, 224);
        qScale = qScale > 128 ? qScale - 96 << 2 : qScale;
        int yDataSize = data.getShort() & 0xffff;
        int uDataSize = data.getShort() & 0xffff;
        int vDataSize;
        if (hdrSize > 7) {
            vDataSize = data.getShort() & 0xffff;
        } else if (alphaInfo == 0) {
            vDataSize = sliceSize - hdrSize - yDataSize - uDataSize;
        } else {
            throw new IllegalArgumentException("Alpha frame slice is missing the V plane size");
        }

        int colorBytes = hdrSize + yDataSize + uDataSize + vDataSize;
        if (yDataSize == 0 || uDataSize == 0 || vDataSize == 0 || colorBytes > sliceSize)
            throw new IllegalArgumentException("Damaged ProRes plane lengths");

        int blocks = sliceMbCount << 2;
        int[] y = new int[sliceMbCount << 8];
        decodeOnePlane(bitstream(data, yDataSize), blocks, y, scaleMat(qMatLuma, qScale), scan, mbX, mbY, 0);
        int[] u = new int[blocks << 6];
        decodeOnePlane(bitstream(data, uDataSize), blocks, u, scaleMat(qMatChroma, qScale), scan, mbX, mbY, 1);
        int[] v = new int[blocks << 6];
        decodeOnePlane(bitstream(data, vDataSize), blocks, v, scaleMat(qMatChroma, qScale), scan, mbX, mbY, 2);

        putSlice444(result, lowBits, lumaStride, mbX, mbY, y, u, v, sliceMbCount);

        int sliceW = sliceMbCount << 4;
        int sliceH = 16;
        int nSamples = sliceW * sliceH;
        int alphaBytes = sliceSize - colorBytes;
        if (alphaInfo == 1 || alphaInfo == 2) {
            if (alphaBytes <= 0 || data.remaining() < alphaBytes)
                throw new IllegalArgumentException("Missing alpha plane");
            int depth = alphaInfo == 2 ? 16 : 8;
            BitReader alphaBits = BitReader.createBitReader(NIOUtils.read(data, alphaBytes));
            short[] rect = new short[nSamples];
            decodeSliceAlpha(alphaBits, depth, rect, alphaBytes << 3);
            int base = (mbY << 4) * lumaStride + (mbX << 4);
            if (base + ((sliceH - 1) * lumaStride) + sliceW > alpha16.length)
                throw new IllegalArgumentException("Alpha rectangle outside the picture");
            for (int row = 0; row < sliceH; row++)
                System.arraycopy(rect, row * sliceW, alpha16, base + row * lumaStride, sliceW);
        } else if (alphaInfo == 0) {
            // No declared alpha: any trailing slice bytes are encoder padding,
            // the whole plane is reported opaque.
            int base = (mbY << 4) * lumaStride + (mbX << 4);
            for (int row = 0; row < sliceH; row++)
                fill(alpha16, base + row * lumaStride, sliceW, (short) 65535);
        } else {
            throw new IllegalArgumentException("Unsupported alpha info " + alphaInfo);
        }
    }

    static void decodeSliceAlpha(BitReader bits, int depth, short[] dst, int regionBits) {
        int mod = 1 << depth;
        int mask = mod - 1;
        int dbits = depth == 16 ? 7 : 4;
        int prev = mask;
        int i = 0;
        while (i < dst.length) {
            int flag = readAlphaBits(bits, 1, regionBits);
            int val;
            if (flag == 1) {
                val = (prev + readAlphaBits(bits, depth, regionBits)) & mask;
            } else {
                int code = readAlphaBits(bits, dbits, regionBits);
                int mag = (code + 2) >> 1;
                int delta = (code & 1) == 1 ? -mag : mag;
                val = (prev + delta) & mask;
            }
            dst[i] = (short) (depth == 16 ? val : val * 257);
            prev = val;
            i++;
            if (i < dst.length) {
                int control = readAlphaBits(bits, 1, regionBits);
                if (control == 0) {
                    int run = readAlphaBits(bits, 4, regionBits);
                    if (run == 0)
                        run = readAlphaBits(bits, 11, regionBits);
                    if (run <= 0 || i + run > dst.length)
                        throw new IllegalArgumentException("Alpha run exceeds the slice rectangle");
                    short repeated = (short) (depth == 16 ? prev : prev * 257);
                    while (run-- > 0)
                        dst[i++] = repeated;
                }
            }
        }
    }

    private static int readAlphaBits(BitReader bits, int n, int regionBits) {
        if (bits.position() + n > regionBits)
            throw new IllegalArgumentException("Truncated alpha bitstream");
        return bits.readNBit(n);
    }

    private void putSlice444(byte[][] result, byte[][] lowBits, int lumaStride, int mbX, int mbY, int[] y, int[] u,
            int[] v, int sliceMbCount) {
        putPlane444(result[0], lowBits != null ? lowBits[0] : null, lumaStride, mbX, mbY, y, sliceMbCount);
        putPlane444(result[1], lowBits != null ? lowBits[1] : null, lumaStride, mbX, mbY, u, sliceMbCount);
        putPlane444(result[2], lowBits != null ? lowBits[2] : null, lumaStride, mbX, mbY, v, sliceMbCount);
    }

    private void putPlane444(byte[] plane, byte[] lowBits, int stride, int mbX, int mbY, int[] blocks, int mbPerSlice) {
        int off = (mbX << 4) + (mbY << 4) * stride;
        for (int k = 0; k < mbPerSlice; k++) {
            int blk = k << 8;
            putBlock(plane, lowBits, off, stride, blocks, blk, 0, 0);
            putBlock(plane, lowBits, off + 8 * stride, stride, blocks, blk + 64, 0, 0);
            putBlock(plane, lowBits, off + 8, stride, blocks, blk + 128, 0, 0);
            putBlock(plane, lowBits, off + 8 * stride + 8, stride, blocks, blk + 192, 0, 0);
            off += 16;
        }
    }

    public Picture[] decodeFields(ByteBuffer data, byte[][][] target) {
        return decodeFieldsHiBD(data, target, null);
    }
    
    public Picture[] decodeFieldsHiBD(ByteBuffer data, byte[][][] target, byte[][][] lowBits) {
        FrameHeader fh = readFrameHeader(data);

        int codedWidth = (fh.width + 15) & ~0xf;
        int codedHeight = (fh.height + 15) & ~0xf;

        int lumaSize = codedWidth * codedHeight;
        int chromaSize = lumaSize >> 1;

        if (fh.frameType == 0) {
            if (target == null || target[0][0].length < lumaSize || target[0][1].length < chromaSize
                    || target[0][2].length < chromaSize) {
                throw new RuntimeException("Provided output picture won't fit into provided buffer");
            }

            decodePicture(data, target[0], lowBits[0], fh.width, fh.height, codedWidth >> 4, fh.qMatLuma,
                    fh.qMatChroma, fh.scan, 0, fh.chromaType);
            return new Picture[] {
                    Picture.createPicture(codedWidth, codedHeight, target[0], ColorSpace.YUV422) };
        } else {
            lumaSize >>= 1;
            chromaSize >>= 1;
            if (target == null || target[0][0].length < lumaSize || target[0][1].length < chromaSize
                    || target[0][2].length < chromaSize || target[1][0].length < lumaSize
                    || target[1][1].length < chromaSize || target[1][2].length < chromaSize) {
                throw new RuntimeException("Provided output picture won't fit into provided buffer");
            }

            decodePicture(data, target[fh.topFieldFirst ? 0 : 1], lowBits[fh.topFieldFirst ? 0 : 1], fh.width,
                    fh.height >> 1, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma, fh.scan, 0, fh.chromaType);

            decodePicture(data, target[fh.topFieldFirst ? 1 : 0], lowBits[fh.topFieldFirst ? 0 : 1], fh.width,
                    fh.height >> 1, codedWidth >> 4, fh.qMatLuma, fh.qMatChroma, fh.scan, 0, fh.chromaType);

            return new Picture[] {
                    Picture.createPicture(codedWidth, codedHeight >> 1, target[0], ColorSpace.YUV422),
                    Picture.createPicture(codedWidth, codedHeight >> 1, target[1], ColorSpace.YUV422) };
        }
    }

    public static FrameHeader readFrameHeader(ByteBuffer inp) {
        int frameSize = inp.getInt();
        String sig = readSig(inp);
        if (!"icpf".equals(sig))
            throw new RuntimeException("Not a prores frame");

        short hdrSize = inp.getShort();
        short version = inp.getShort();

        int res1 = inp.getInt();

        short width = inp.getShort();
        short height = inp.getShort();

        int flags1 = inp.get();

        int frameType = (flags1 >> 2) & 3;
        int chromaType = (flags1 >> 6) & 3;

        int[] scan;
        boolean topFieldFirst = false;

        if (frameType == 0) {
            scan = progressive_scan;
        } else {
            scan = interlaced_scan;
            if (frameType == 1)
                topFieldFirst = true;
        }

        inp.get(); // reserved
        inp.get(); // primaries
        inp.get(); // transfer function
        inp.get(); // matrix
        int pixFmt = inp.get() & 0xff;
        inp.get(); // reserved

        int flags2 = inp.get() & 0xff;

        int[] qMatLuma = new int[64];
        int[] qMatChroma = new int[64];

        if (hasQMatLuma(flags2)) {
            readQMat(inp, qMatLuma, scan);
        } else {
            fill(qMatLuma, 4);
        }

        if (hasQMatChroma(flags2)) {
            readQMat(inp, qMatChroma, scan);
        } else {
            fill(qMatChroma, 4);
        }

        inp.position(
                inp.position() + hdrSize - (20 + (hasQMatLuma(flags2) ? 64 : 0) + (hasQMatChroma(flags2) ? 64 : 0)));

        return new FrameHeader(frameSize - hdrSize - 8, width, height, frameType, topFieldFirst, scan, qMatLuma,
                qMatChroma, chromaType, pixFmt & 0xf, version & 0xffff);
    }

    static final String readSig(ByteBuffer inp) {
        byte[] sig = new byte[4];
        inp.get(sig);
        return Platform.stringFromBytes(sig);
    }

    protected void decodePicture(ByteBuffer data, byte[][] result, byte[][] lowBits, int width, int height,
            int mbWidth, int[] qMatLuma, int[] qMatChroma, int[] scan, int pictureType, int chromaType) {
        ProresConsts.PictureHeader ph = readPictureHeader(data);

        int mbX = 0, mbY = 0;
        int sliceMbCount = 1 << ph.log2SliceMbWidth;
        for (int i = 0; i < ph.sliceSizes.length; i++) {

            while (mbWidth - mbX < sliceMbCount)
                sliceMbCount >>= 1;

            decodeSlice(NIOUtils.read(data, ph.sliceSizes[i]), qMatLuma, qMatChroma, scan, sliceMbCount, mbX, mbY,
                    ph.sliceSizes[i], result, lowBits, width, pictureType, chromaType);

            mbX += sliceMbCount;
            if (mbX == mbWidth) {
                sliceMbCount = 1 << ph.log2SliceMbWidth;
                mbX = 0;
                mbY++;
            }
        }
    }

    public static PictureHeader readPictureHeader(ByteBuffer inp) {
        int hdrSize = (inp.get() & 0xff) >> 3;
        inp.getInt();
        int sliceCount = inp.getShort();

        int a = inp.get() & 0xff;
        int log2SliceMbWidth = a >> 4;

        short[] sliceSizes = new short[sliceCount];
        for (int i = 0; i < sliceCount; i++) {
            sliceSizes[i] = inp.getShort();
        }
        return new PictureHeader(log2SliceMbWidth, sliceSizes);
    }

    private void decodeSlice(ByteBuffer data, int[] qMatLuma, int[] qMatChroma, int[] scan, int sliceMbCount, int mbX,
            int mbY, short sliceSize, byte[][] result, byte[][] lowBits, int lumaStride, int pictureType, int chromaType) {

        int hdrSize = (data.get() & 0xff) >> 3;
        int qScale = clip(data.get() & 0xff, 1, 224);
        qScale = qScale > 128 ? qScale - 96 << 2 : qScale;
        int yDataSize = data.getShort();
        int uDataSize = data.getShort();
        int vDataSize = hdrSize > 7 ? data.getShort() : sliceSize - uDataSize - yDataSize - hdrSize;

        int[] y = new int[sliceMbCount << 8];
        decodeOnePlane(bitstream(data, yDataSize), sliceMbCount << 2, y, scaleMat(qMatLuma, qScale), scan, mbX, mbY, 0);
        int chromaBlkCount = (sliceMbCount << chromaType) >> 1;
        int[] u = new int[chromaBlkCount << 6];
        decodeOnePlane(bitstream(data, uDataSize), chromaBlkCount, u, scaleMat(qMatChroma, qScale), scan, mbX, mbY, 1);
        int[] v = new int[chromaBlkCount << 6];
        decodeOnePlane(bitstream(data, vDataSize), chromaBlkCount, v, scaleMat(qMatChroma, qScale), scan, mbX, mbY, 2);

        putSlice(result, lowBits, lumaStride, mbX, mbY, y, u, v, pictureType == 0 ? 0 : 1, pictureType == 2 ? 1 : 0,
                chromaType, sliceMbCount);
    }

    public static final int[] scaleMat(int[] qMatLuma, int qScale) {
        int[] res = new int[qMatLuma.length];
        for (int i = 0; i < qMatLuma.length; i++)
            res[i] = qMatLuma[i] * qScale;

        return res;
    }

    static final BitReader bitstream(ByteBuffer data, int dataSize) {
        return BitReader.createBitReader(NIOUtils.read(data, dataSize));
    }

    static final int clip(int val, int min, int max) {
        return val < min ? min : (val > max ? max : val);
    }

    protected void putSlice(byte[][] result, byte[][] lowBits, int lumaStride, int mbX, int mbY, int[] y, int[] u,
            int[] v, int dist, int shift, int chromaType, int sliceMbCount) {
        int chromaStride = lumaStride >> 1;

        putLuma(result[0], lowBits != null ? lowBits[0] : null, shift * lumaStride, lumaStride << dist, mbX, mbY,
                y, sliceMbCount, dist, shift);
        if (chromaType == 2) {
            putChroma(result[1], lowBits != null ? lowBits[1] : null, shift * chromaStride, chromaStride << dist,
                    mbX, mbY, u, sliceMbCount, dist, shift);
            putChroma(result[2], lowBits != null ? lowBits[2] : null, shift * chromaStride, chromaStride << dist,
                    mbX, mbY, v, sliceMbCount, dist, shift);
        } else {
            putLuma(result[1], lowBits != null ? lowBits[1] : null, shift * lumaStride, lumaStride << dist, mbX,
                    mbY, u, sliceMbCount, dist, shift);
            putLuma(result[2], lowBits != null ? lowBits[2] : null, shift * lumaStride, lumaStride << dist, mbX,
                    mbY, v, sliceMbCount, dist, shift);
        }
    }

    private void putLuma(byte[] y, byte[] lowBits, int off, int stride, int mbX, int mbY, int[] luma, int mbPerSlice, int dist,
            int shift) {
        off += (mbX << 4) + (mbY << 4) * stride;
        for (int k = 0; k < mbPerSlice; k++) {
            putBlock(y, lowBits, off, stride, luma, k << 8, dist, shift);
            putBlock(y, lowBits, off + 8, stride, luma, (k << 8) + 64, dist, shift);
            putBlock(y, lowBits, off + 8 * stride, stride, luma, (k << 8) + 128, dist, shift);
            putBlock(y, lowBits, off + 8 * stride + 8, stride, luma, (k << 8) + 192, dist, shift);
            off += 16;
        }
    }

    private void putChroma(byte[] y, byte[] lowBits, int off, int stride, int mbX, int mbY, int[] chroma, int mbPerSlice, int dist,
            int shift) {
        off += (mbX << 3) + (mbY << 4) * stride;
        for (int k = 0; k < mbPerSlice; k++) {
            putBlock(y, lowBits, off, stride, chroma, k << 7, dist, shift);
            putBlock(y, lowBits, off + 8 * stride, stride, chroma, (k << 7) + 64, dist, shift);
            off += 8;
        }
    }

    private void putBlock(byte[] square, byte[] lowBits, int sqOff, int sqStride, int[] flat, int flOff, int dist,
            int shift) {
        for (int i = 0, dstOff = sqOff, srcOff = flOff; i < 8; i++, dstOff += sqStride, srcOff += 8) {
            for (int j = 0; j < 8; j++) {
                int round = MathUtil.clip((flat[j + srcOff] + 2) >> 2, 1, 255);
                square[j + dstOff] = (byte) (round - 128);
            }
        }

        if (lowBits != null) {
            for (int i = 0, dstOff = sqOff, srcOff = flOff; i < 8; i++, dstOff += sqStride, srcOff += 8) {
                for (int j = 0; j < 8; j++) {
                    int val = MathUtil.clip(flat[j + srcOff], 4, 1019);
                    int round = MathUtil.clip((flat[j + srcOff] + 2) >> 2, 1, 255);
                    lowBits[j + dstOff] = (byte) (val - (round << 2));
                }
            }
        }
    }
    
    static final boolean hasQMatChroma(int flags2) {
        return (flags2 & 1) != 0;
    }

    static final void readQMat(ByteBuffer inp, int[] qMatLuma, int[] scan) {
        byte[] b = new byte[64];
        inp.get(b);
        for (int i = 0; i < 64; i++) {
            qMatLuma[i] = b[scan[i]] & 0xff;
        }
    }

    static final boolean hasQMatLuma(int flags2) {
        return (flags2 & 2) != 0;
    }

    public boolean isProgressive(ByteBuffer data) {
        return (((data.get(20) & 0xff) >> 2) & 3) == 0;
    }

    @UsedViaReflection
    public static int probe(ByteBuffer data) {
        if (data.get(4) == 'i' && data.get(5) == 'c' && data.get(6) == 'p' && data.get(7) == 'f')
            return 100;
        return 0;
    }

    @Override
    public VideoCodecMeta getCodecMeta(ByteBuffer data) {
        FrameHeader fh = readFrameHeader(data);
        return org.jcodec.common.VideoCodecMeta.createSimpleVideoCodecMeta(new Size(fh.width, fh.height),
                fh.chromaType == 2 ? ColorSpace.YUV422 : ColorSpace.YUV444);
    }
}