// Tests for PES optional-header fields carried on MPEG-2 normal video
// stream_ids: PES_private_data (16 bytes) and the PES_extension_flag_2
// extension field ("extension 2").
//
// The input TS is assembled by hand from the syntax tables so that optional
// fields the muxer does not normally emit (ESCR, ES_rate, additional copy
// info, ...) sit between PTS/DTS and the private data, and so that the
// optional header can be cut inside PES_private_data and inside extension 2
// across two TS packets with a complete PES on another PID in between.
// The muxer is used to produce the same kind of media for cross-checking.

#include "task_support/check.h"

#include "common.h"
#include "crc.h"
#include "mpegts_demuxer.h"
#include "mpegts_muxer.h"
#include "simple_buffer.h"
#include "ts_packet.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

using namespace mpegts;

namespace {

constexpr uint8_t kVideoStreamType = 0x1b; // H.264
constexpr uint8_t kAudioStreamType = 0x0f; // AAC (ADTS)
constexpr uint16_t kVideoPid = 256;
constexpr uint16_t kAudioPid = 257;
constexpr uint16_t kPmtPid = 100;
constexpr uint16_t kPcrPid = 300;

constexpr uint8_t kVideoStreamId = 0xe0; // MPEG-2 normal video_stream()
constexpr uint8_t kAudioStreamId = 0xc0;

struct CapturedFrame {
    uint64_t pts = 0;
    uint64_t dts = 0;
    uint8_t streamId = 0;
    std::vector<uint8_t> data;
    std::vector<uint8_t> privateData;
    std::vector<uint8_t> extension2;
    bool hasPrivateData = false;
    bool hasExtension2 = false;
    bool completed = false;
    bool broken = false;
};

std::vector<CapturedFrame> capture(MpegTsDemuxer &rDemuxer) {
    std::vector<CapturedFrame> lFrames;
    rDemuxer.esOutCallback = [&lFrames](const EsFrame &rFrame) {
        CapturedFrame lCaptured;
        lCaptured.pts = rFrame.mPts;
        lCaptured.dts = rFrame.mDts;
        lCaptured.streamId = rFrame.mStreamId;
        lCaptured.hasPrivateData = rFrame.mHasPesPrivateData;
        lCaptured.privateData = rFrame.mPesPrivateData;
        lCaptured.hasExtension2 = rFrame.mHasPesExtension2;
        lCaptured.extension2 = rFrame.mPesExtension2;
        lCaptured.completed = rFrame.mCompleted;
        lCaptured.broken = rFrame.mBroken;
        if (!rFrame.mData->empty()) {
            lCaptured.data.assign(rFrame.mData->data(), rFrame.mData->data() + rFrame.mData->size());
        }
        lFrames.push_back(lCaptured);
    };
    return lFrames;
}

void appendBytes(SimpleBuffer &rOut, const std::vector<uint8_t> &rBytes) {
    if (!rBytes.empty()) {
        rOut.append(rBytes.data(), rBytes.size());
    }
}

void padToPacket(SimpleBuffer &rPacket) {
    const size_t lSize = rPacket.size();
    if (lSize >= kTsPacketSize_188) {
        return;
    }
    std::vector<uint8_t> lStuff(kTsPacketSize_188 - lSize, 0xff);
    rPacket.append(lStuff.data(), lStuff.size());
}

void addPsiPacket(SimpleBuffer &rOut, SimpleBuffer &rSection, uint16_t pid, uint8_t cc) {
    SimpleBuffer lPacket;
    TsHeader lTs;
    lTs.mPayloadUnitStartIndicator = 1;
    lTs.mPid = pid;
    lTs.mAdaptationFieldControl = MpegTsAdaptationFieldType::mPayloadOnly;
    lTs.mContinuityCounter = cc;
    lTs.encode(lPacket);
    lPacket.write1Byte(0); // pointer_field
    lPacket.append(rSection.data(), rSection.size());
    padToPacket(lPacket);
    rOut.append(lPacket.data(), lPacket.size());
}

void addPat(SimpleBuffer &rOut) {
    SimpleBuffer lSection;
    PATHeader lPat;
    lPat.mTableId = 0x00;
    lPat.mSectionSyntaxIndicator = 1;
    lPat.mB0 = 0;
    lPat.mReserved0 = 0x3;
    lPat.mTransportStreamId = 0;
    lPat.mReserved1 = 0x3;
    lPat.mVersionNumber = 0;
    lPat.mCurrentNextIndicator = 1;
    lPat.mSectionNumber = 0;
    lPat.mLastSectionNumber = 0;
    lPat.mSectionLength = 4 + 4 + 5;
    lPat.encode(lSection);
    lSection.write2Bytes(0x0001);                        // program_number
    lSection.write2Bytes(0xe000 | (kPmtPid & 0x1fff));   // program_map_PID
    const uint32_t lCrc = crc32(lSection.data(), static_cast<int>(lSection.size()));
    lSection.write4Bytes(lCrc);
    addPsiPacket(rOut, lSection, 0x0000, 0);
}

void addPmt(SimpleBuffer &rOut) {
    SimpleBuffer lSection;
    PMTHeader lPmt;
    lPmt.mTableId = 0x02;
    lPmt.mSectionSyntaxIndicator = 1;
    lPmt.mB0 = 0;
    lPmt.mReserved0 = 0x3;
    lPmt.mProgramNumber = 0x0001;
    lPmt.mReserved1 = 0x3;
    lPmt.mVersionNumber = 0;
    lPmt.mCurrentNextIndicator = 1;
    lPmt.mSectionNumber = 0;
    lPmt.mLastSectionNumber = 0;
    lPmt.mReserved2 = 0x7;
    lPmt.mPcrPid = kPcrPid;
    lPmt.mReserved3 = 0xf;
    lPmt.mProgramInfoLength = 0;
    lPmt.mInfos.emplace_back(std::make_shared<PMTElementInfo>(kVideoStreamType, kVideoPid));
    lPmt.mInfos.emplace_back(std::make_shared<PMTElementInfo>(kAudioStreamType, kAudioPid));
    lPmt.mSectionLength = (lPmt.size() - 3 + 4) & 0x3ff;
    lPmt.encode(lSection);
    const uint32_t lCrc = crc32(lSection.data(), static_cast<int>(lSection.size()));
    lSection.write4Bytes(lCrc);
    addPsiPacket(rOut, lSection, kPmtPid, 0);
}

// Builds one TS packet. When withAdaptation is false the packet is payload
// only and the payload must fill the 184 available bytes. When true the
// adaptation field absorbs the remaining space (with optional random access
// indicator).
void addTsPacket(SimpleBuffer &rOut, uint16_t pid, bool pusi, uint8_t cc,
                 const std::vector<uint8_t> &rPayload, bool withAdaptation,
                 bool randomAccess) {
    SimpleBuffer lPacket;
    TsHeader lTs;
    lTs.mPayloadUnitStartIndicator = pusi ? 1 : 0;
    lTs.mPid = pid;
    lTs.mContinuityCounter = cc;
    lTs.mAdaptationFieldControl = withAdaptation
                                      ? MpegTsAdaptationFieldType::mPayloadAdaptionBoth
                                      : MpegTsAdaptationFieldType::mPayloadOnly;
    lTs.encode(lPacket);

    if (withAdaptation) {
        const size_t lPayloadSize = rPayload.size();
        if (lPayloadSize >= 184) {
            return;
        }
        const uint8_t lAfLength = static_cast<uint8_t>(183 - lPayloadSize);
        lPacket.write1Byte(lAfLength);
        if (lAfLength > 0) {
            lPacket.write1Byte(randomAccess ? 0x40 : 0x00);
            for (size_t i = 1; i < lAfLength; ++i) {
                lPacket.write1Byte(0xff);
            }
        }
    }

    appendBytes(lPacket, rPayload);
    padToPacket(lPacket);
    rOut.append(lPacket.data(), lPacket.size());
}

struct OptionalPesSpec {
    uint8_t streamId = kVideoStreamId;
    uint64_t pts = 90000;
    uint64_t dts = 90000;
    bool withEscr = false;
    bool withEsRate = false;
    bool withAddCopyInfo = false;
    bool withPrivateData = false;
    std::vector<uint8_t> privateData;
    bool withExtension2 = false;
    std::vector<uint8_t> extension2;
};

// Returns the PES optional header bytes (everything covered by
// PES_header_data_length) and the header length field value.
std::vector<uint8_t> buildOptionalHeader(const OptionalPesSpec &rSpec, uint8_t &rHeaderDataLength) {
    SimpleBuffer lBytes;

    if (rSpec.withEscr) {
        // ESCR: reserved(2) + 33-bit base + reserved + 9-bit extension.
        lBytes.write1Byte(0x21);
        lBytes.write1Byte(0x00);
        lBytes.write1Byte(0x01);
        lBytes.write1Byte(0x00);
        lBytes.write1Byte(0x01);
        lBytes.write1Byte(0x81);
    }
    if (rSpec.withEsRate) {
        lBytes.write1Byte(0x80);
        lBytes.write1Byte(0x00);
        lBytes.write1Byte(0x01);
    }
    if (rSpec.withAddCopyInfo) {
        lBytes.write1Byte(0x7f);
    }

    const bool lHasExtension = rSpec.withPrivateData || rSpec.withExtension2;
    if (lHasExtension) {
        uint8_t lExtFlags = 0;
        if (rSpec.withPrivateData) {
            lExtFlags |= 0x80; // PES_private_data_flag
        }
        if (rSpec.withExtension2) {
            lExtFlags |= 0x01; // PES_extension_flag_2
        }
        lBytes.write1Byte(lExtFlags);

        if (rSpec.withPrivateData) {
            lBytes.append(rSpec.privateData.data(), 16);
        }
        if (rSpec.withExtension2) {
            lBytes.write1Byte(static_cast<uint8_t>(0x80 | (rSpec.extension2.size() & 0x7f)));
            appendBytes(lBytes, rSpec.extension2);
        }
    }

    // PTS/DTS are prepended by the caller; compute the total length here.
    const size_t lPtsDtsLength = (rSpec.dts != rSpec.pts) ? 10 : 5;
    rHeaderDataLength = static_cast<uint8_t>(lPtsDtsLength + lBytes.size());

    std::vector<uint8_t> lOut;
    SimpleBuffer lPtsDts;
    if (rSpec.dts != rSpec.pts) {
        writePts(lPtsDts, 3, rSpec.pts);
        writePts(lPtsDts, 1, rSpec.dts);
    } else {
        writePts(lPtsDts, 2, rSpec.pts);
    }
    if (!lPtsDts.empty()) {
        lOut.assign(lPtsDts.data(), lPtsDts.data() + lPtsDts.size());
    }
    if (!lBytes.empty()) {
        lOut.insert(lOut.end(), lBytes.data(), lBytes.data() + lBytes.size());
    }
    return lOut;
}

// Builds the complete PES header (start code through optional fields).
std::vector<uint8_t> buildPesHeader(const OptionalPesSpec &rSpec, size_t payloadSize,
                                    size_t &rOptionalHeaderSize) {
    uint8_t lHeaderDataLength = 0;
    const std::vector<uint8_t> lOptional = buildOptionalHeader(rSpec, lHeaderDataLength);
    rOptionalHeaderSize = lOptional.size();

    PESHeader lPes;
    lPes.mStreamId = rSpec.streamId;
    lPes.mOriginalOrCopy = 0x01;
    lPes.mMarkerBits = 0x02;
    lPes.mPtsDtsFlags = (rSpec.dts != rSpec.pts) ? 0x03 : 0x02;
    lPes.mHeaderDataLength = lHeaderDataLength;
    lPes.mEscrFlag = rSpec.withEscr ? 1 : 0;
    lPes.mEsRateFlag = rSpec.withEsRate ? 1 : 0;
    lPes.mAddCopyInfoFlag = rSpec.withAddCopyInfo ? 1 : 0;
    lPes.mPesExtFlag = (rSpec.withPrivateData || rSpec.withExtension2) ? 1 : 0;

    const size_t lPesPacketLength = lHeaderDataLength + payloadSize + 3;
    lPes.mPesPacketLength = static_cast<uint16_t>(lPesPacketLength);

    SimpleBuffer lBuffer;
    lPes.encode(lBuffer);
    std::vector<uint8_t> lOut(lBuffer.data(), lBuffer.data() + lBuffer.size());
    lOut.insert(lOut.end(), lOptional.begin(), lOptional.end());
    return lOut;
}

std::vector<uint8_t> makePayload(size_t size, uint8_t seed) {
    std::vector<uint8_t> lPayload(size);
    for (size_t i = 0; i < size; ++i) {
        lPayload[i] = static_cast<uint8_t>(seed + i * 7);
    }
    return lPayload;
}

std::vector<uint8_t> makePrivateData(uint8_t seed) {
    std::vector<uint8_t> lData(16);
    for (size_t i = 0; i < lData.size(); ++i) {
        lData[i] = static_cast<uint8_t>(seed + i);
    }
    return lData;
}

std::vector<uint8_t> makeExtension2(size_t size, uint8_t seed) {
    std::vector<uint8_t> lData(size);
    for (size_t i = 0; i < size; ++i) {
        lData[i] = static_cast<uint8_t>(seed + i * 3);
    }
    return lData;
}

// Builds a TS stream with one video PES whose optional header is split after
// splitOffset optional-header bytes. When interleaveAudio is true a complete
// audio PES on another PID is inserted between the two video packets.
std::vector<uint8_t> buildSplitStream(const OptionalPesSpec &rSpec,
                                      const std::vector<uint8_t> &rPayload,
                                      size_t splitOffset,
                                      bool interleaveAudio) {
    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lHeader = buildPesHeader(rSpec, rPayload.size(), lOptionalSize);

    std::vector<uint8_t> lPes(lHeader);
    lPes.insert(lPes.end(), rPayload.begin(), rPayload.end());

    SimpleBuffer lBuffer;
    addPat(lBuffer);
    addPmt(lBuffer);

    const size_t lFirstChunk = std::min(splitOffset, lPes.size());
    std::vector<uint8_t> lFirst(lPes.begin(), lPes.begin() + lFirstChunk);
    addTsPacket(lBuffer, kVideoPid, true, 0, lFirst, true, true);

    if (interleaveAudio) {
        OptionalPesSpec lAudioSpec;
        lAudioSpec.streamId = kAudioStreamId;
        lAudioSpec.pts = 1234;
        lAudioSpec.dts = 1234;
        size_t lAudioOptional = 0;
        const std::vector<uint8_t> lAudioHeader =
            buildPesHeader(lAudioSpec, 8, lAudioOptional);
        std::vector<uint8_t> lAudioPes(lAudioHeader);
        const std::vector<uint8_t> lAudioPayload = makePayload(8, 0xa0);
        lAudioPes.insert(lAudioPes.end(), lAudioPayload.begin(), lAudioPayload.end());
        // Adaption-field stuffing keeps the PES payload length exact.
        addTsPacket(lBuffer, kAudioPid, true, 0, lAudioPes, true, false);
    }

    std::vector<uint8_t> lRest(lPes.begin() + lFirstChunk, lPes.end());
    addTsPacket(lBuffer, kVideoPid, false, 1, lRest, true, false);

    return std::vector<uint8_t>(lBuffer.data(), lBuffer.data() + lBuffer.size());
}

std::vector<uint8_t> buildSinglePacketStream(const OptionalPesSpec &rSpec,
                                             const std::vector<uint8_t> &rPayload) {
    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lHeader = buildPesHeader(rSpec, rPayload.size(), lOptionalSize);
    std::vector<uint8_t> lPes(lHeader);
    lPes.insert(lPes.end(), rPayload.begin(), rPayload.end());

    SimpleBuffer lBuffer;
    addPat(lBuffer);
    addPmt(lBuffer);
    addTsPacket(lBuffer, kVideoPid, true, 0, lPes, lPes.size() <= 184, true);
    return std::vector<uint8_t>(lBuffer.data(), lBuffer.data() + lBuffer.size());
}

void decodeBuffer(MpegTsDemuxer &rDemuxer, const std::vector<uint8_t> &rStream) {
    SimpleBuffer lIn;
    if (!rStream.empty()) {
        lIn.append(rStream.data(), rStream.size());
    }
    rDemuxer.decode(lIn);
}

// ---------------------------------------------------------------------
// decode
// ---------------------------------------------------------------------

int testDecodeAllOptionalFields() {
    OptionalPesSpec lSpec;
    lSpec.pts = 90000;
    lSpec.dts = 81000; // force PTS+DTS
    lSpec.withEscr = true;
    lSpec.withEsRate = true;
    lSpec.withAddCopyInfo = true;
    lSpec.withPrivateData = true;
    lSpec.privateData = makePrivateData(0x10);
    lSpec.withExtension2 = true;
    lSpec.extension2 = makeExtension2(20, 0x40);
    const std::vector<uint8_t> lPayload = makePayload(40, 0x80);

    const std::vector<uint8_t> lStream = buildSinglePacketStream(lSpec, lPayload);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lStream);

    TASK_CHECK(lFrames.size() == 1);
    const CapturedFrame &rFrame = lFrames[0];
    TASK_CHECK(rFrame.streamId == kVideoStreamId);
    TASK_CHECK(rFrame.pts == lSpec.pts);
    TASK_CHECK(rFrame.dts == lSpec.dts);
    TASK_CHECK(rFrame.data == lPayload);
    TASK_CHECK(rFrame.hasPrivateData);
    TASK_CHECK(rFrame.privateData == lSpec.privateData);
    TASK_CHECK(rFrame.hasExtension2);
    TASK_CHECK(rFrame.extension2 == lSpec.extension2);
    TASK_CHECK(rFrame.completed);
    TASK_CHECK(!rFrame.broken);
    return 0;
}

int testDecodeSplitInsidePrivateData() {
    OptionalPesSpec lSpec;
    lSpec.pts = 111111;
    lSpec.dts = 111111;
    lSpec.withEscr = true;
    lSpec.withPrivateData = true;
    lSpec.privateData = makePrivateData(0x30);
    lSpec.withExtension2 = true;
    lSpec.extension2 = makeExtension2(12, 0x60);
    const std::vector<uint8_t> lPayload = makePayload(30, 0x01);

    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lHeader = buildPesHeader(lSpec, lPayload.size(), lOptionalSize);

    // Locate the private data: 6 fixed PES bytes + 5 PTS + 6 ESCR + 1
    // extension flags byte.
    const size_t lPrivateStart = 6 + 5 + 6 + 1;
    const size_t lSplit = lPrivateStart + 7; // inside the 16 private bytes
    TASK_CHECK(lSplit < lHeader.size());

    const std::vector<uint8_t> lStream = buildSplitStream(lSpec, lPayload, lSplit, true);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lStream);

    // The audio PES completes on its own PID while the video header is still
    // waiting for its continuation packet.
    TASK_CHECK(lFrames.size() == 2);

    const CapturedFrame *pVideo = nullptr;
    const CapturedFrame *pAudio = nullptr;
    for (const CapturedFrame &rFrame : lFrames) {
        if (rFrame.streamId == kVideoStreamId) {
            pVideo = &rFrame;
        } else if (rFrame.streamId == kAudioStreamId) {
            pAudio = &rFrame;
        }
    }

    TASK_CHECK(pAudio != nullptr);
    TASK_CHECK(pAudio->pts == 1234);
    TASK_CHECK(!pAudio->hasPrivateData);
    TASK_CHECK(!pAudio->hasExtension2);

    TASK_CHECK(pVideo != nullptr);
    TASK_CHECK(pVideo->pts == lSpec.pts);
    TASK_CHECK(pVideo->dts == lSpec.dts);
    TASK_CHECK(pVideo->data == lPayload);
    TASK_CHECK(pVideo->hasPrivateData);
    TASK_CHECK(pVideo->privateData == lSpec.privateData);
    TASK_CHECK(pVideo->hasExtension2);
    TASK_CHECK(pVideo->extension2 == lSpec.extension2);
    TASK_CHECK(pVideo->completed);
    TASK_CHECK(!pVideo->broken);
    return 0;
}

int testDecodeSplitInsideExtension2() {
    OptionalPesSpec lSpec;
    lSpec.pts = 222222;
    lSpec.dts = 222222;
    lSpec.withPrivateData = true;
    lSpec.privateData = makePrivateData(0x70);
    lSpec.withExtension2 = true;
    lSpec.extension2 = makeExtension2(40, 0x20);
    const std::vector<uint8_t> lPayload = makePayload(25, 0x55);

    // 6 fixed PES bytes + 5 PTS + extension flags byte + 16 private bytes +
    // extension-2 length byte, then cut 9 bytes into the extension content.
    size_t lSplit = 6 + 5 + 1 + 16 + 1 + 9;

    const std::vector<uint8_t> lStream = buildSplitStream(lSpec, lPayload, lSplit, true);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lStream);

    TASK_CHECK(lFrames.size() == 2);

    const CapturedFrame *pVideo = nullptr;
    const CapturedFrame *pAudio = nullptr;
    for (const CapturedFrame &rFrame : lFrames) {
        if (rFrame.streamId == kVideoStreamId) {
            pVideo = &rFrame;
        } else if (rFrame.streamId == kAudioStreamId) {
            pAudio = &rFrame;
        }
    }

    TASK_CHECK(pAudio != nullptr);
    TASK_CHECK(pVideo != nullptr);
    TASK_CHECK(pVideo->data == lPayload);
    TASK_CHECK(pVideo->hasPrivateData);
    TASK_CHECK(pVideo->privateData == lSpec.privateData);
    TASK_CHECK(pVideo->hasExtension2);
    TASK_CHECK(pVideo->extension2 == lSpec.extension2);
    TASK_CHECK(!pVideo->broken);
    return 0;
}

int testMissingContinuationNextPusi() {
    OptionalPesSpec lFirst;
    lFirst.pts = 5000;
    lFirst.withPrivateData = true;
    lFirst.privateData = makePrivateData(0x11);
    lFirst.withExtension2 = true;
    lFirst.extension2 = makeExtension2(10, 0x31);
    const std::vector<uint8_t> lFirstPayload = makePayload(20, 0x03);

    OptionalPesSpec lSecond;
    lSecond.pts = 6000;
    lSecond.withPrivateData = true;
    lSecond.privateData = makePrivateData(0x99);
    lSecond.withExtension2 = true;
    lSecond.extension2 = makeExtension2(6, 0x77);
    const std::vector<uint8_t> lSecondPayload = makePayload(15, 0x44);

    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lFirstHeader =
        buildPesHeader(lFirst, lFirstPayload.size(), lOptionalSize);
    const size_t lSplit = 6 + 5 + 1 + 4; // inside private data
    TASK_CHECK(lSplit < lFirstHeader.size());

    SimpleBuffer lBuffer;
    addPat(lBuffer);
    addPmt(lBuffer);
    std::vector<uint8_t> lFirstPart(lFirstHeader.begin(), lFirstHeader.begin() + lSplit);
    addTsPacket(lBuffer, kVideoPid, true, 0, lFirstPart, true, true);

    // Next PUSI on the same PID arrives without the continuation packet.
    size_t lSecondOptionalSize = 0;
    const std::vector<uint8_t> lSecondHeader =
        buildPesHeader(lSecond, lSecondPayload.size(), lSecondOptionalSize);
    std::vector<uint8_t> lSecondPes(lSecondHeader);
    lSecondPes.insert(lSecondPes.end(), lSecondPayload.begin(), lSecondPayload.end());
    addTsPacket(lBuffer, kVideoPid, true, 1, lSecondPes, true, false);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, std::vector<uint8_t>(lBuffer.data(), lBuffer.data() + lBuffer.size()));

    TASK_CHECK(lFrames.size() == 2);
    TASK_CHECK(lFrames[0].broken);
    TASK_CHECK(!lFrames[0].hasPrivateData);
    TASK_CHECK(!lFrames[0].hasExtension2);
    TASK_CHECK(lFrames[0].data.empty());

    TASK_CHECK(!lFrames[1].broken);
    TASK_CHECK(lFrames[1].data == lSecondPayload);
    TASK_CHECK(lFrames[1].hasPrivateData);
    TASK_CHECK(lFrames[1].privateData == lSecond.privateData);
    TASK_CHECK(lFrames[1].extension2 == lSecond.extension2);
    return 0;
}

int testMissingContinuationFinish() {
    OptionalPesSpec lSpec;
    lSpec.pts = 7000;
    lSpec.withPrivateData = true;
    lSpec.privateData = makePrivateData(0x22);
    lSpec.withExtension2 = true;
    lSpec.extension2 = makeExtension2(18, 0x12);
    const std::vector<uint8_t> lPayload = makePayload(12, 0x08);

    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lHeader = buildPesHeader(lSpec, lPayload.size(), lOptionalSize);
    const size_t lSplit = 6 + 5 + 1 + 3; // inside private data
    TASK_CHECK(lSplit < lHeader.size());

    SimpleBuffer lBuffer;
    addPat(lBuffer);
    addPmt(lBuffer);
    std::vector<uint8_t> lFirst(lHeader.begin(), lHeader.begin() + lSplit);
    addTsPacket(lBuffer, kVideoPid, true, 0, lFirst, true, false);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, std::vector<uint8_t>(lBuffer.data(), lBuffer.data() + lBuffer.size()));
    TASK_CHECK(lFrames.empty());

    lDemuxer.finish();
    TASK_CHECK(lFrames.size() == 1);
    TASK_CHECK(lFrames[0].broken);
    TASK_CHECK(!lFrames[0].hasPrivateData);
    TASK_CHECK(!lFrames[0].hasExtension2);

    // The broken private identifier must not bleed into the next PES on the
    // same PID.
    OptionalPesSpec lNext;
    lNext.pts = 7500;
    lNext.withPrivateData = true;
    lNext.privateData = makePrivateData(0x91);
    lNext.withExtension2 = true;
    lNext.extension2 = makeExtension2(4, 0x63);
    const std::vector<uint8_t> lNextPayload = makePayload(9, 0x0b);
    size_t lNextOptional = 0;
    const std::vector<uint8_t> lNextHeader = buildPesHeader(lNext, lNextPayload.size(), lNextOptional);
    std::vector<uint8_t> lNextPes(lNextHeader);
    lNextPes.insert(lNextPes.end(), lNextPayload.begin(), lNextPayload.end());
    SimpleBuffer lContinue;
    addTsPacket(lContinue, kVideoPid, true, 1, lNextPes, true, false);
    decodeBuffer(lDemuxer, std::vector<uint8_t>(lContinue.data(), lContinue.data() + lContinue.size()));

    TASK_CHECK(lFrames.size() == 2);
    TASK_CHECK(!lFrames[1].broken);
    TASK_CHECK(lFrames[1].data == lNextPayload);
    TASK_CHECK(lFrames[1].privateData == lNext.privateData);
    TASK_CHECK(lFrames[1].extension2 == lNext.extension2);
    return 0;
}

int testMissingContinuationCcError() {
    OptionalPesSpec lSpec;
    lSpec.pts = 8000;
    lSpec.withPrivateData = true;
    lSpec.privateData = makePrivateData(0x33);
    lSpec.withExtension2 = true;
    lSpec.extension2 = makeExtension2(9, 0x18);
    const std::vector<uint8_t> lPayload = makePayload(10, 0x09);

    size_t lOptionalSize = 0;
    const std::vector<uint8_t> lHeader = buildPesHeader(lSpec, lPayload.size(), lOptionalSize);
    const size_t lSplit = 6 + 5 + 1 + 5;
    TASK_CHECK(lSplit < lHeader.size());

    SimpleBuffer lBuffer;
    addPat(lBuffer);
    addPmt(lBuffer);
    std::vector<uint8_t> lFirst(lHeader.begin(), lHeader.begin() + lSplit);
    addTsPacket(lBuffer, kVideoPid, true, 0, lFirst, true, false);

    // Continuation packet with a continuity counter gap.
    std::vector<uint8_t> lRest(lHeader.begin() + lSplit, lHeader.end());
    lRest.insert(lRest.end(), lPayload.begin(), lPayload.end());
    addTsPacket(lBuffer, kVideoPid, false, 5, lRest, true, false);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    uint32_t lCcErrors = 0;
    lDemuxer.ccErrorCallback = [&lCcErrors](uint16_t, uint8_t, uint8_t) { ++lCcErrors; };
    decodeBuffer(lDemuxer, std::vector<uint8_t>(lBuffer.data(), lBuffer.data() + lBuffer.size()));

    TASK_CHECK(lCcErrors >= 1);
    TASK_CHECK(lFrames.size() == 1);
    TASK_CHECK(lFrames[0].broken);
    TASK_CHECK(!lFrames[0].hasPrivateData);
    TASK_CHECK(!lFrames[0].hasExtension2);
    return 0;
}

// ---------------------------------------------------------------------
// roundtrip
// ---------------------------------------------------------------------

int testMuxerRoundtrip() {
    std::map<uint8_t, int> lStreamMap;
    lStreamMap[kVideoStreamType] = kVideoPid;

    std::vector<uint8_t> lTs;
    MpegTsMuxer lMuxer(lStreamMap, kPmtPid, kPcrPid, MpegTsMuxer::MuxType::h222Type);
    bool lPacketSizeOk = true;
    lMuxer.tsOutCallback = [&lTs, &lPacketSizeOk](SimpleBuffer &rSb, uint8_t, bool) {
        if (rSb.size() % kTsPacketSize_188 != 0) {
            lPacketSizeOk = false;
        }
        if (!rSb.empty()) {
            lTs.insert(lTs.end(), rSb.data(), rSb.data() + rSb.size());
        }
    };

    struct FrameSpec {
        uint64_t pts;
        uint64_t dts;
        std::vector<uint8_t> privateData;
        std::vector<uint8_t> extension2;
    };
    std::vector<FrameSpec> lSpecs;
    lSpecs.push_back({1000, 1000, makePrivateData(0x02), makeExtension2(33, 0x08)});
    lSpecs.push_back({2000, 1900, makePrivateData(0x52), makeExtension2(5, 0x66)});
    lSpecs.push_back({3000, 3000, makePrivateData(0xa2), makeExtension2(64, 0x04)});

    for (size_t i = 0; i < lSpecs.size(); ++i) {
        EsFrame lFrame;
        const std::vector<uint8_t> lPayload = makePayload(60 + i * 70, static_cast<uint8_t>(0x10 + i * 0x30));
        lFrame.mData->append(lPayload.data(), lPayload.size());
        lFrame.mPts = lSpecs[i].pts;
        lFrame.mDts = lSpecs[i].dts;
        lFrame.mStreamType = kVideoStreamType;
        lFrame.mStreamId = kVideoStreamId;
        lFrame.mPid = kVideoPid;
        lFrame.mRandomAccess = (i == 0) ? 1 : 0;
        lFrame.mHasPesPrivateData = true;
        lFrame.mPesPrivateData = lSpecs[i].privateData;
        lFrame.mHasPesExtension2 = true;
        lFrame.mPesExtension2 = lSpecs[i].extension2;
        lMuxer.encode(lFrame);
    }

    TASK_CHECK(lPacketSizeOk);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lTs);

    TASK_CHECK(lFrames.size() == lSpecs.size());
    for (size_t i = 0; i < lSpecs.size() && i < lFrames.size(); ++i) {
        const std::vector<uint8_t> lPayload = makePayload(60 + i * 70, static_cast<uint8_t>(0x10 + i * 0x30));
        TASK_CHECK(lFrames[i].pts == lSpecs[i].pts);
        TASK_CHECK(lFrames[i].dts == lSpecs[i].dts);
        TASK_CHECK(lFrames[i].data == lPayload);
        TASK_CHECK(lFrames[i].hasPrivateData);
        TASK_CHECK(lFrames[i].privateData == lSpecs[i].privateData);
        TASK_CHECK(lFrames[i].hasExtension2);
        TASK_CHECK(lFrames[i].extension2 == lSpecs[i].extension2);
        TASK_CHECK(lFrames[i].completed);
    }
    return 0;
}

// Splits a single-PID muxer output's video PES into two TS packets so that
// the optional header is cut at splitOffset. The PAT/PMT packets are kept, and
// a complete audio PES on kAudioPid is emitted between the two video halves.
// The muxed PES is located by walking the TS packets and concatenating the
// payload of the video PID, so this does not depend on muxer internals.
bool resegmentVideo(const std::vector<uint8_t> &rMuxed,
                    size_t splitOffset,
                    const std::vector<uint8_t> &rAudioPes,
                    std::vector<uint8_t> &rOutStream) {
    std::vector<uint8_t> lVideoPes;
    std::vector<uint8_t> lPsiPrefix;
    bool lHaveVideo = false;
    uint8_t lCc = 0;

    for (size_t lOffset = 0; lOffset + kTsPacketSize_188 <= rMuxed.size();
         lOffset += kTsPacketSize_188) {
        SimpleBuffer lPacket;
        lPacket.append(rMuxed.data() + lOffset, kTsPacketSize_188);
        TsHeader lTs;
        lTs.decode(lPacket);

        if (!lHaveVideo && lTs.mPid != kVideoPid) {
            lPsiPrefix.insert(lPsiPrefix.end(), rMuxed.begin() + lOffset,
                              rMuxed.begin() + lOffset + kTsPacketSize_188);
        }
        if (lTs.mPid != kVideoPid || !lTs.hasPayload()) {
            continue;
        }
        lHaveVideo = true;
        lCc = lTs.mContinuityCounter;

        if (lTs.hasAdaptationField()) {
            AdaptationFieldHeader lAf;
            lAf.decode(lPacket);
            if (lAf.mAdaptationFieldLength > 0) {
                lPacket.skip(lAf.mAdaptationFieldLength - 1);
            }
        }
        const size_t lLeft = lPacket.dataLeft();
        if (lLeft > 0) {
            lVideoPes.insert(lVideoPes.end(), lPacket.currentData(),
                             lPacket.currentData() + lLeft);
        }
    }

    TASK_CHECK(!lVideoPes.empty());
    TASK_CHECK(lVideoPes.size() >= 6);

    // The muxer's finishing TS packet may be padded with filler after the PES;
    // trim to PES_packet_length so the re-segmented PES is exact.
    const size_t lPesPacketLength =
        (static_cast<size_t>(lVideoPes[4]) << 8) | lVideoPes[5];
    if (lPesPacketLength != 0) {
        lVideoPes.resize(std::min(lVideoPes.size(), 6 + lPesPacketLength));
    }
    TASK_CHECK(splitOffset < lVideoPes.size());

    SimpleBuffer lOut;
    appendBytes(lOut, lPsiPrefix);

    std::vector<uint8_t> lFirst(lVideoPes.begin(), lVideoPes.begin() + splitOffset);
    addTsPacket(lOut, kVideoPid, true, lCc, lFirst, true, true);

    OptionalPesSpec lAudioSpec;
    lAudioSpec.streamId = kAudioStreamId;
    lAudioSpec.pts = 777;
    lAudioSpec.dts = 777;
    size_t lAudioOptional = 0;
    const std::vector<uint8_t> lAudioHeader = buildPesHeader(lAudioSpec, rAudioPes.size(), lAudioOptional);
    std::vector<uint8_t> lFullAudio(lAudioHeader);
    lFullAudio.insert(lFullAudio.end(), rAudioPes.begin(), rAudioPes.end());
    addTsPacket(lOut, kAudioPid, true, 0, lFullAudio, true, false);

    std::vector<uint8_t> lRest(lVideoPes.begin() + splitOffset, lVideoPes.end());
    addTsPacket(lOut, kVideoPid, false, static_cast<uint8_t>((lCc + 1) & 0x0f), lRest, true, false);

    rOutStream.assign(lOut.data(), lOut.data() + lOut.size());
    return true;
}

int testMuxerSplitHeaderRoundtrip() {
    // Build a frame with a long extension 2 so the optional header is large,
    // mux it, then re-segment the muxed video PES so the optional header is
    // cut inside private data and inside extension 2 across two TS packets,
    // with a complete PES on another PID in between.
    std::map<uint8_t, int> lStreamMap;
    lStreamMap[kVideoStreamType] = kVideoPid;
    lStreamMap[kAudioStreamType] = kAudioPid;

    const std::vector<uint8_t> lPrivate = makePrivateData(0x5a);
    const std::vector<uint8_t> lExtension2 = makeExtension2(48, 0x3c);
    const std::vector<uint8_t> lPayload = makePayload(80, 0x21);

    std::vector<uint8_t> lTs;
    MpegTsMuxer lMuxer(lStreamMap, kPmtPid, kPcrPid, MpegTsMuxer::MuxType::h222Type);
    bool lPacketSizeOk = true;
    lMuxer.tsOutCallback = [&lTs, &lPacketSizeOk](SimpleBuffer &rSb, uint8_t, bool) {
        if (rSb.size() % kTsPacketSize_188 != 0) {
            lPacketSizeOk = false;
        }
        if (!rSb.empty()) {
            lTs.insert(lTs.end(), rSb.data(), rSb.data() + rSb.size());
        }
    };

    EsFrame lVideo;
    lVideo.mData->append(lPayload.data(), lPayload.size());
    lVideo.mPts = 4242;
    lVideo.mDts = 4142;
    lVideo.mStreamType = kVideoStreamType;
    lVideo.mStreamId = kVideoStreamId;
    lVideo.mPid = kVideoPid;
    lVideo.mHasPesPrivateData = true;
    lVideo.mPesPrivateData = lPrivate;
    lVideo.mHasPesExtension2 = true;
    lVideo.mPesExtension2 = lExtension2;
    lMuxer.encode(lVideo, 0, true);

    MpegTsDemuxer lSourceDemuxer;
    std::vector<CapturedFrame> lSourceFrames = capture(lSourceDemuxer);
    decodeBuffer(lSourceDemuxer, lTs);
    TASK_CHECK(lSourceFrames.size() == 1);
    TASK_CHECK(lSourceFrames[0].privateData == lPrivate);
    TASK_CHECK(lSourceFrames[0].extension2 == lExtension2);

    const std::vector<uint8_t> lAudioPayload = makePayload(10, 0xa0);

    // Split offsets measured from the start of the PES header:
    // 6 fixed bytes + 10 PTS/DTS + 1 extension-flags byte puts private data at
    // byte 17; extension 2 content starts at 17 + 16 + 1 (length byte) = 34.
    const size_t lPrivateStart = 6 + 10 + 1;
    const size_t lExtension2Start = lPrivateStart + 16 + 1;

    for (size_t lSplit : {lPrivateStart + 7, lExtension2Start + 11}) {
        std::vector<uint8_t> lSegmented;
        TASK_CHECK(resegmentVideo(lTs, lSplit, lAudioPayload, lSegmented));

        MpegTsDemuxer lDemuxer;
        std::vector<CapturedFrame> lFrames = capture(lDemuxer);
        decodeBuffer(lDemuxer, lSegmented);

        const CapturedFrame *pVideo = nullptr;
        const CapturedFrame *pAudio = nullptr;
        for (const CapturedFrame &rFrame : lFrames) {
            if (rFrame.streamId == kVideoStreamId) {
                pVideo = &rFrame;
            } else if (rFrame.streamId == kAudioStreamId) {
                pAudio = &rFrame;
            }
        }

        TASK_CHECK(pAudio != nullptr);
        TASK_CHECK(pAudio->data == lAudioPayload);
        TASK_CHECK(!pAudio->hasPrivateData);
        TASK_CHECK(!pAudio->hasExtension2);

        TASK_CHECK(pVideo != nullptr);
        TASK_CHECK(pVideo->pts == 4242);
        TASK_CHECK(pVideo->dts == 4142);
        TASK_CHECK(pVideo->data == lPayload);
        TASK_CHECK(pVideo->hasPrivateData);
        TASK_CHECK(pVideo->privateData == lPrivate);
        TASK_CHECK(pVideo->hasExtension2);
        TASK_CHECK(pVideo->extension2 == lExtension2);
        TASK_CHECK(pVideo->completed);
        TASK_CHECK(!pVideo->broken);
    }

    return 0;
}

// ---------------------------------------------------------------------
// compatibility
// ---------------------------------------------------------------------

int testLegacyPlainPesUnchanged() {
    // Frames without optional fields must produce the same payload, PTS/DTS
    // and no optional fields, exactly like the old interface.
    std::map<uint8_t, int> lStreamMap;
    lStreamMap[kVideoStreamType] = kVideoPid;

    std::vector<uint8_t> lTs;
    MpegTsMuxer lMuxer(lStreamMap, kPmtPid, kVideoPid, MpegTsMuxer::MuxType::h222Type);
    bool lPacketSizeOk = true;
    lMuxer.tsOutCallback = [&lTs, &lPacketSizeOk](SimpleBuffer &rSb, uint8_t, bool) {
        if (rSb.size() % kTsPacketSize_188 != 0) {
            lPacketSizeOk = false;
        }
        if (!rSb.empty()) {
            lTs.insert(lTs.end(), rSb.data(), rSb.data() + rSb.size());
        }
    };

    for (uint64_t i = 0; i < 20; ++i) {
        EsFrame lFrame;
        const std::vector<uint8_t> lPayload = makePayload(static_cast<size_t>(1 + i * 37), static_cast<uint8_t>(i));
        lFrame.mData->append(lPayload.data(), lPayload.size());
        lFrame.mPts = 1000 + i * 10;
        lFrame.mDts = lFrame.mPts;
        lFrame.mStreamType = kVideoStreamType;
        lFrame.mStreamId = kVideoStreamId;
        lFrame.mPid = kVideoPid;
        lFrame.mRandomAccess = (i % 5 == 0) ? 1 : 0;
        lMuxer.encode(lFrame);
    }

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lTs);

    TASK_CHECK(lPacketSizeOk);
    TASK_CHECK(lFrames.size() == 20);
    for (size_t i = 0; i < lFrames.size(); ++i) {
        const std::vector<uint8_t> lPayload = makePayload(static_cast<size_t>(1 + i * 37), static_cast<uint8_t>(i));
        TASK_CHECK(lFrames[i].data == lPayload);
        TASK_CHECK(lFrames[i].pts == 1000 + i * 10);
        TASK_CHECK(lFrames[i].dts == lFrames[i].pts);
        TASK_CHECK(!lFrames[i].hasPrivateData);
        TASK_CHECK(!lFrames[i].hasExtension2);
        TASK_CHECK(lFrames[i].completed);
    }
    return 0;
}

int testHandBuiltPlainPes() {
    OptionalPesSpec lSpec;
    lSpec.pts = 4321;
    lSpec.dts = 4321;
    const std::vector<uint8_t> lPayload = makePayload(37, 0x77);

    const std::vector<uint8_t> lStream = buildSinglePacketStream(lSpec, lPayload);

    MpegTsDemuxer lDemuxer;
    std::vector<CapturedFrame> lFrames = capture(lDemuxer);
    decodeBuffer(lDemuxer, lStream);

    TASK_CHECK(lFrames.size() == 1);
    TASK_CHECK(lFrames[0].data == lPayload);
    TASK_CHECK(lFrames[0].pts == 4321);
    TASK_CHECK(lFrames[0].dts == 4321);
    TASK_CHECK(!lFrames[0].hasPrivateData);
    TASK_CHECK(!lFrames[0].hasExtension2);
    return 0;
}

} // namespace

const struct task_case task_cases[] = {
    {"decode", "all_optional_fields", testDecodeAllOptionalFields},
    {"decode", "split_inside_private_data", testDecodeSplitInsidePrivateData},
    {"decode", "split_inside_extension2", testDecodeSplitInsideExtension2},
    {"decode", "missing_continuation_next_pusi", testMissingContinuationNextPusi},
    {"decode", "missing_continuation_finish", testMissingContinuationFinish},
    {"decode", "missing_continuation_cc_error", testMissingContinuationCcError},
    {"roundtrip", "muxer_roundtrip", testMuxerRoundtrip},
    {"roundtrip", "muxer_split_header", testMuxerSplitHeaderRoundtrip},
    {"compatibility", "legacy_plain_pes", testLegacyPlainPesUnchanged},
    {"compatibility", "hand_built_plain_pes", testHandBuiltPlainPes},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
