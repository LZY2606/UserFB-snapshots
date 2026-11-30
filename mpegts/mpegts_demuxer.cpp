#include "mpegts_demuxer.h"

#include "common.h"

#include <algorithm>

namespace mpegts {

#define LOG(level, msg) if (streamInfoCallback != nullptr) { streamInfoCallback(level, msg); }

namespace {

// Decode a 5-byte PTS/DTS field (the bitstream syntax is the same for both).
bool decodePesTimestamp(const std::vector<uint8_t>& rBytes, size_t& rPos, uint64_t& rValue) {
    if (rPos + 5 > rBytes.size()) {
        return false;
    }

    const uint8_t b0 = rBytes[rPos];
    const uint8_t b1 = rBytes[rPos + 1];
    const uint8_t b2 = rBytes[rPos + 2];
    const uint8_t b3 = rBytes[rPos + 3];
    const uint8_t b4 = rBytes[rPos + 4];
    rPos += 5;

    rValue = (static_cast<uint64_t>((b0 >> 1) & 0x07) << 30) |
             (static_cast<uint64_t>(b1) << 22) |
             (static_cast<uint64_t>((b2 >> 1) & 0x7f) << 15) |
             (static_cast<uint64_t>(b3) << 7) |
             (static_cast<uint64_t>(b4 >> 1) & 0x7f);

    return true;
}

} // namespace

bool MpegTsDemuxer::checkSync(SimpleBuffer& rIn) {
    uint8_t currentSyncByte = *(rIn.currentData());

    if (rIn.dataLeft() > kTsPacketSize_188) {
        uint8_t nextSyncByte = *(rIn.currentData() + kTsPacketSize_188);
        return currentSyncByte == kTsPacketSyncByte && nextSyncByte == kTsPacketSyncByte;
    }

    return currentSyncByte == kTsPacketSyncByte;
}

uint8_t MpegTsDemuxer::decode(SimpleBuffer &rIn) {
    if (!mRestData.empty()) {
        rIn.prepend(mRestData.data(), mRestData.size());
        mRestData.clear();
    }

    while (rIn.dataLeft() >= kTsPacketSize_188) {
        if (!checkSync(rIn)) {
            // If TS packet sync is lost, skip one byte and continue until the 188 bytes packet sync is found again
            mBytesDroppedToRecoverSync++;
            rIn.skip(1);
            continue;
        }

        if (mBytesDroppedToRecoverSync > 0) {
            // Here we have recovered sync again, notify the user about the lost sync and the number of bytes dropped
            // and reset the counter and state flag.
            LOG(LogLevel::kWarning, "Lost sync in TS stream, dropped " +
                                    std::to_string(mBytesDroppedToRecoverSync) +
                                    " bytes to recover TS sync");
            mBytesDroppedToRecoverSync = 0;
        }

        // We have a full TS packet starting at the current position in rIn, start parsing
        parseTsPacket(rIn);
    }

    if (rIn.dataLeft()) {
        // Save the rest of the data for next decode-call
        mRestData.append(rIn.currentData(), rIn.dataLeft());
    }

    rIn.clear();
    return 0;
}

void MpegTsDemuxer::parseTsPacket(mpegts::SimpleBuffer& rSb) {
    const size_t lTSPacketStartPos = rSb.pos();

    TsHeader lTsHeader;
    lTsHeader.decode(rSb);
    if (lTsHeader.mPid == 0x1FFF) {
        // Null packet, skip the rest
        rSb.skip(kTsPacketSize_188 - (rSb.pos() - lTSPacketStartPos));
        return;
    }

    uint8_t lRandomAccessIndicator = 0;
    bool lCcError = false;
    if (!parseAdaptationField(lTsHeader, rSb, kTsPacketSize_188 - (rSb.pos() - lTSPacketStartPos), lRandomAccessIndicator, lCcError)) {
        LOG(LogLevel::kWarning, "Failed to parse adaptation field");
        return;
    }

    if (!lTsHeader.hasPayload()) {
        rSb.skip(kTsPacketSize_188 - (rSb.pos() - lTSPacketStartPos));
        return;
    }

    if (lTsHeader.mPid == kPatId && mPmtId == 0) {
        // Found PAT, parse it to get PMT pid
        if (!parsePat(lTsHeader, rSb)) {
            LOG(LogLevel::kWarning, "Failed to parse PAT");
        }
    }
    else if (mEsFrames.empty() && mPmtId != 0 && lTsHeader.mPid == mPmtId) {
        // Found PMT, parse it to get ES PIDs
        if (!parsePmt(lTsHeader, rSb)) {
            LOG(LogLevel::kWarning, "Failed to parse PMT");
        }
    }
    else if (mEsFrames.find(lTsHeader.mPid) != mEsFrames.end()) {
        // Found an ES PID, parse it, may contain a PCR as well
        if (kTsPacketSize_188 > rSb.pos() - lTSPacketStartPos) {
            size_t sizeOfPesPayload = kTsPacketSize_188 - (rSb.pos() - lTSPacketStartPos);
            if (!parsePes(lTsHeader, lRandomAccessIndicator, rSb, sizeOfPesPayload, lCcError)) {
                LOG(LogLevel::kWarning, "Failed to parse PES");
            }
        }
    }

    if (kTsPacketSize_188 < rSb.pos() - lTSPacketStartPos) {
        LOG(LogLevel::kWarning, "Read more than expected data from the packet, bytes consumed: " +
                                                   std::to_string(rSb.pos() - lTSPacketStartPos) +
                                                   " expected less than 188");
    } else {
        // Some functions might not consume the whole packet, which is ok, skip the rest
        rSb.skip(kTsPacketSize_188 - (rSb.pos() - lTSPacketStartPos));
    }
}

bool MpegTsDemuxer::parseAdaptationField(const mpegts::TsHeader& rTsHeader, mpegts::SimpleBuffer& rSb, size_t bytesLeftInPacket, uint8_t& randomAccessIndicator, bool& ccError) {
    uint8_t lDiscontinuityIndicator = 0;
    randomAccessIndicator = 0;
    ccError = false;

    if (rTsHeader.hasAdaptationField()) {
        AdaptationFieldHeader lAdaptionField;
        lAdaptionField.decode(rSb);
        lDiscontinuityIndicator = lAdaptionField.mDiscontinuityIndicator;
        randomAccessIndicator = lAdaptionField.mRandomAccessIndicator;

        if (lAdaptionField.mAdaptationFieldLength > 0) {
            bytesLeftInPacket -= 2; // Decode of adaptation field with a length > 0 consumes 2 bytes
            if (lAdaptionField.mAdaptationFieldLength > bytesLeftInPacket) {
                LOG(LogLevel::kWarning, "Adaptation field length is larger than the remaining packet size, broken packet");
                return false;
            }

            if (shouldParsePcr(rTsHeader.mPid)) {
                parsePcr(lAdaptionField, rSb);
            } else {
                // Just skip the adaptation field, -1 for the byte following the length field
                rSb.skip(lAdaptionField.mAdaptationFieldLength - 1);
            }
        }
    }
    ccError = checkContinuityCounter(rTsHeader, lDiscontinuityIndicator);

    return true;
}

bool MpegTsDemuxer::parsePat(const TsHeader& rTsHeader, SimpleBuffer &rSb) {
    if (rTsHeader.mPayloadUnitStartIndicator == 0x01) {
        uint8_t lPointField = rSb.read1Byte();
        rSb.skip(lPointField);

        mPatHeader.decode(rSb);
        if (mPatHeader.mSectionLength > 0x3FD) {
            LOG(LogLevel::kWarning, "PAT section length is too large");
            return false;
        } else if (mPatHeader.mB0 != 0 || mPatHeader.mSectionSyntaxIndicator != 1) {
            LOG(LogLevel::kWarning, "PAT section syntax is not as expected");
            return false;
        }

        uint16_t bytesLeftMinusCRC32 = mPatHeader.mSectionLength - 5 - 4; // 5 bytes for the header, 5 bytes for CRC_32
        while (bytesLeftMinusCRC32 >= 4) {
            uint16_t programNumber = rSb.read2Bytes();
            if (programNumber == 0) {
                // Network PID, skip
                rSb.skip(2);
            } else {
                mPmtId = rSb.read2Bytes() & 0x1fff;
                mPatIsValid = true;
            }
            bytesLeftMinusCRC32 -= 4;
        }

        rSb.skip(4); // Skip CRC_32

        if (streamInfoCallback != nullptr) {
            mPatHeader.print(LogLevel::kTrace, streamInfoCallback);
        }
    }
    return mPatIsValid;
}

bool MpegTsDemuxer::parsePmt(const TsHeader& rTsHeader, SimpleBuffer &rSb) {
    if (rTsHeader.mPayloadUnitStartIndicator == 0x01) {
        uint8_t lPointField = rSb.read1Byte();
        rSb.skip(lPointField);

        mPmtHeader.decode(rSb);

        if (mPmtHeader.mSectionLength > 0x3FD) {
            LOG(LogLevel::kWarning, "PMT section length is too large");
            return false;
        } else if (mPmtHeader.mB0 != 0 || mPmtHeader.mSectionSyntaxIndicator != 1) {
            LOG(LogLevel::kWarning, "PMT section syntax is not as expected");
            return false;
        }

        mPcrId = mPmtHeader.mPcrPid;
        for (const std::shared_ptr<PMTElementInfo>& mInfo : mPmtHeader.mInfos) {
            mEsFrames[mInfo->mElementaryPid] = EsFrame(mInfo->mStreamType, mInfo->mElementaryPid);

            mStreamPidMap[mInfo->mStreamType] = mInfo->mElementaryPid;
        }
        mPmtIsValid = true;

        if (streamInfoCallback != nullptr) {
            mPmtHeader.print(LogLevel::kTrace, streamInfoCallback);
        }
    }

    return mPmtIsValid;
}

bool MpegTsDemuxer::isMpeg2VideoStreamId(uint8_t streamId) {
    // Normal MPEG-2 video_stream() stream_id range, ISO/IEC 13818-1 Table 2-22.
    return streamId >= 0xE0 && streamId <= 0xEF;
}

bool MpegTsDemuxer::decodeOptionalPesFields(const PESHeader& rHeader, const std::vector<uint8_t>& rBytes, EsFrame& rFrame) {
    size_t lPos = 0;

    if (rHeader.mPtsDtsFlags == 0x02) {
        uint64_t lPts = 0;
        if (!decodePesTimestamp(rBytes, lPos, lPts)) {
            return false;
        }
        rFrame.mPts = lPts;
        rFrame.mDts = lPts;
    } else if (rHeader.mPtsDtsFlags == 0x03) {
        uint64_t lPts = 0;
        uint64_t lDts = 0;
        if (!decodePesTimestamp(rBytes, lPos, lPts)) {
            return false;
        }
        if (!decodePesTimestamp(rBytes, lPos, lDts)) {
            return false;
        }
        rFrame.mPts = lPts;
        rFrame.mDts = lDts;
    } else if (rHeader.mPtsDtsFlags == 0x01) {
        // Reserved value, the syntax does not define the field layout.
        return false;
    }

    // Standard optional fields between PTS/DTS and the PES extension. Their
    // business meaning is irrelevant here, but the sizes are needed to find
    // the true start of PES_private_data / PES_extension_flag_2.
    if (rHeader.mEscrFlag) {
        lPos += 6; // ESCR
    }
    if (rHeader.mEsRateFlag) {
        lPos += 3; // ES_rate
    }
    if (rHeader.mDsmTrickModeFlag) {
        lPos += 1; // DSM_trick_mode
    }
    if (rHeader.mAddCopyInfoFlag) {
        lPos += 1; // additional_copy_info
    }
    if (rHeader.mPesCrcFlag) {
        lPos += 2; // previous_PES_packet_CRC
    }
    if (lPos > rBytes.size()) {
        return false;
    }

    if (rHeader.mPesExtFlag) {
        if (lPos >= rBytes.size()) {
            return false;
        }

        const uint8_t lExtFlags = rBytes[lPos++];

        if (lExtFlags & 0x80) {
            // PES_private_data_flag, exactly 16 bytes.
            if (lPos + 16 > rBytes.size()) {
                return false;
            }
            rFrame.mPesPrivateData.assign(rBytes.begin() + lPos, rBytes.begin() + lPos + 16);
            rFrame.mHasPesPrivateData = true;
            lPos += 16;
        }
        if (lExtFlags & 0x40) {
            // pack_header_field_flag: 1 byte length + pack_header() data.
            if (lPos >= rBytes.size()) {
                return false;
            }
            const size_t lPackLength = rBytes[lPos++];
            if (lPos + lPackLength > rBytes.size()) {
                return false;
            }
            lPos += lPackLength;
        }
        if (lExtFlags & 0x20) {
            // program_packet_sequence_counter_flag
            lPos += 2;
        }
        if (lExtFlags & 0x10) {
            // P-STD_buffer_flag
            lPos += 2;
        }
        if (lPos > rBytes.size()) {
            return false;
        }

        if (lExtFlags & 0x01) {
            // PES_extension_flag_2: marker_bit(1) + PES_extension_field_length(7)
            // followed by PES_extension_field_data, kept as raw bytes.
            if (lPos >= rBytes.size()) {
                return false;
            }
            const uint8_t lMarkerAndLength = rBytes[lPos++];
            const size_t lExt2Length = lMarkerAndLength & 0x7F;
            if (lPos + lExt2Length > rBytes.size()) {
                return false;
            }
            rFrame.mPesExtension2.assign(rBytes.begin() + lPos, rBytes.begin() + lPos + lExt2Length);
            rFrame.mHasPesExtension2 = true;
            lPos += lExt2Length;
        }
    }

    // Remaining bytes, if any, are stuffing bytes.
    return true;
}

void MpegTsDemuxer::flushEsFrame(EsFrame& rEsFrame, bool broken) {
    if (!esOutCallback) {
        return;
    }

    if (broken) {
        rEsFrame.mBroken = true;
    }
    // A frame that was already flagged broken stays broken.
    rEsFrame.mCompleted = !rEsFrame.mBroken;
    esOutCallback(rEsFrame);
}

void MpegTsDemuxer::dropIncompleteOptionalHeader(uint16_t pid) {
    auto lIt = mPendingOptionalHeader.find(pid);
    if (lIt == mPendingOptionalHeader.end()) {
        return;
    }

    mPendingOptionalHeader.erase(lIt);

    auto lFrameIt = mEsFrames.find(pid);
    if (lFrameIt == mEsFrames.end()) {
        return;
    }

    // The optional header never completed, so PES_private_data /
    // PES_extension_field_2 were never trusted into the frame. Report the
    // frame as broken and start clean so the identifier cannot leak into the
    // next frame on this PID.
    flushEsFrame(lFrameIt->second, true);
    lFrameIt->second.reset();
}

void MpegTsDemuxer::finish() {
    // Any PID still waiting for optional-header continuation bytes has a
    // broken frame in transit.
    while (!mPendingOptionalHeader.empty()) {
        dropIncompleteOptionalHeader(mPendingOptionalHeader.begin()->first);
    }

    for (auto& lEntry : mEsFrames) {
        EsFrame& lFrame = lEntry.second;
        if (lFrame.mData->empty()) {
            continue;
        }
        // Same completion rule as when a new PES starts: an unbounded PES
        // (video, PES_packet_length == 0) can only be considered complete at
        // end of input.
        flushEsFrame(lFrame, lFrame.mExpectedPesPacketLength != 0);
        lFrame.reset();
    }
}

bool MpegTsDemuxer::parsePes(const mpegts::TsHeader& rTsHeader, uint8_t randomAccessIndicator, mpegts::SimpleBuffer& rSb, size_t payloadSize, bool ccError) {
    size_t lPesStartPos = rSb.pos();

    EsFrame& lEsFrame = mEsFrames[rTsHeader.mPid];

    if (ccError && mPendingOptionalHeader.find(rTsHeader.mPid) != mPendingOptionalHeader.end()) {
        // A packet was lost while the optional header was incomplete. The
        // frame cannot be repaired.
        LOG(LogLevel::kWarning, "Continuity error while a PES optional header was incomplete, frame marked broken");
        dropIncompleteOptionalHeader(rTsHeader.mPid);

        if (rTsHeader.mPayloadUnitStartIndicator != 0x01) {
            // Without a PUSI this packet is a continuation of the broken PES;
            // there is no valid payload start to append it to.
            rSb.skip(payloadSize);
            return true;
        }
    }

    if (rTsHeader.mPayloadUnitStartIndicator == 0x01) {
        // TODO: Transport streams with no PES packet size set on video streams will not output the very
        // last frame, since there will be no final packet with mPayloadUnitStartIndicator set. Call
        // finish() once the input is exhausted to flush it.

        if (mPendingOptionalHeader.find(rTsHeader.mPid) != mPendingOptionalHeader.end()) {
            // A new PES starts while the previous one is still missing its
            // optional-header continuation packet.
            dropIncompleteOptionalHeader(rTsHeader.mPid);
        } else if (!lEsFrame.mData->empty()) {
            // We have an old packet with data, flush and reset it before starting a new one
            if (lEsFrame.mExpectedPesPacketLength == 0) {
                flushEsFrame(lEsFrame, false);
            } else {
                // Expected length is set, but we didn't get enough data, deliver what we have as broken
                flushEsFrame(lEsFrame, true);
            }
            lEsFrame.reset();
        } else {
            lEsFrame.reset();
        }

        // Potential old package has been flushed, set random access indicator and start new package
        lEsFrame.mRandomAccess = randomAccessIndicator;

        // The fixed PES header (start code, stream id, length and the three
        // optional-header bytes) must fit in this packet before decoding.
        if (payloadSize - (rSb.pos() - lPesStartPos) < 9) {
            LOG(LogLevel::kWarning, "Corrupt PES header, does not fit in the TS packet payload");
            lEsFrame.mBroken = true;
            return false;
        }

        PESHeader lPesHeader;
        lPesHeader.decode(rSb);
        if (lPesHeader.mMarkerBits != 0x02) {
            LOG(LogLevel::kWarning, "Corrupt PES header, marker bits not as expected");
            return false;
        }

        lEsFrame.mStreamId = lPesHeader.mStreamId;
        lEsFrame.mExpectedPesPacketLength = lPesHeader.mPesPacketLength;

        const size_t lPositionAfterPesHeader = rSb.pos();
        const size_t lConsumed = lPositionAfterPesHeader - lPesStartPos;
        if (lConsumed > payloadSize) {
            LOG(LogLevel::kWarning, "Corrupt PES header, larger than the packet payload");
            return false;
        }
        const size_t lPayloadAvailable = payloadSize - lConsumed;

        if (isMpeg2VideoStreamId(lPesHeader.mStreamId)) {
            const size_t lHeaderDataLength = lPesHeader.mHeaderDataLength;
            const size_t lTake = std::min(lPayloadAvailable, lHeaderDataLength);

            std::vector<uint8_t> lHeaderBytes;
            if (lTake > 0 && rSb.currentData() != nullptr) {
                lHeaderBytes.assign(rSb.currentData(), rSb.currentData() + lTake);
            }
            rSb.skip(lTake);

            if (lHeaderBytes.size() < lHeaderDataLength) {
                // The optional header continues in the next TS packet(s) on
                // this PID. Do not append anything to the frame yet.
                PendingPesOptionalHeader lPending;
                lPending.mHeader = lPesHeader;
                lPending.mNeeded = lHeaderDataLength;
                lPending.mBytes = std::move(lHeaderBytes);
                mPendingOptionalHeader[rTsHeader.mPid] = std::move(lPending);
                return true;
            }

            if (!decodeOptionalPesFields(lPesHeader, lHeaderBytes, lEsFrame)) {
                LOG(LogLevel::kWarning, "Corrupt PES optional header, flags do not match PES_header_data_length");
                lEsFrame.mBroken = true;
            }

            if (lPesHeader.mPesPacketLength != 0) {
                const size_t lOverhead = 3 + lHeaderDataLength;
                lEsFrame.mExpectedPayloadLength = lPesHeader.mPesPacketLength > lOverhead
                                                      ? lPesHeader.mPesPacketLength - lOverhead
                                                      : 0;
            }
        } else {
            // Legacy behaviour for stream ids outside the normal MPEG-2 video
            // range: read PTS/DTS directly and skip the declared rest.
            if (lPesHeader.mPtsDtsFlags == 0x02) {
                lEsFrame.mPts = readPts(rSb);
                lEsFrame.mDts = lEsFrame.mPts;
            } else if (lPesHeader.mPtsDtsFlags == 0x03) {
                lEsFrame.mPts = readPts(rSb);
                // readPts function reads a "PTS", but the bitstream syntax is the same for DTS
                lEsFrame.mDts = readPts(rSb);
            }

            if (lPesHeader.mPesPacketLength != 0) {
                const size_t lOverhead = 3 + lPesHeader.mHeaderDataLength;
                lEsFrame.mExpectedPayloadLength = lPesHeader.mPesPacketLength > lOverhead
                                                      ? lPesHeader.mPesPacketLength - lOverhead
                                                      : 0;
            }

            // Skip the rest of the header data
            size_t bytesRead = rSb.pos() - lPositionAfterPesHeader;
            if (bytesRead > lPesHeader.mHeaderDataLength) {
                LOG(LogLevel::kWarning, "Corrupt PES header, skipping packet");
                return false;
            }
            rSb.skip(lPesHeader.mHeaderDataLength - bytesRead);
        }
    } else if (mPendingOptionalHeader.find(rTsHeader.mPid) != mPendingOptionalHeader.end()) {
        // Continuation packet carrying the rest of the PES optional header.
        PendingPesOptionalHeader& lPending = mPendingOptionalHeader[rTsHeader.mPid];

        const size_t lStillNeeded = lPending.mNeeded - lPending.mBytes.size();
        const size_t lTake = std::min(payloadSize, lStillNeeded);
        if (lTake > 0 && rSb.currentData() != nullptr) {
            lPending.mBytes.insert(lPending.mBytes.end(), rSb.currentData(), rSb.currentData() + lTake);
        }
        rSb.skip(lTake);

        if (lPending.mBytes.size() < lPending.mNeeded) {
            // Still incomplete, keep waiting for the next packet on this PID.
            return true;
        }

        PESHeader lHeader = lPending.mHeader;
        std::vector<uint8_t> lHeaderBytes = std::move(lPending.mBytes);
        mPendingOptionalHeader.erase(rTsHeader.mPid);

        if (!decodeOptionalPesFields(lHeader, lHeaderBytes, lEsFrame)) {
            LOG(LogLevel::kWarning, "Corrupt PES optional header, flags do not match PES_header_data_length");
            lEsFrame.mBroken = true;
        }

        if (lHeader.mPesPacketLength != 0) {
            const size_t lOverhead = 3 + lHeader.mHeaderDataLength;
            lEsFrame.mExpectedPayloadLength = lHeader.mPesPacketLength > lOverhead
                                                  ? lHeader.mPesPacketLength - lOverhead
                                                  : 0;
        }
    }

    if (rSb.pos() - lPesStartPos > payloadSize) {
        LOG(LogLevel::kWarning, "Read more PES data than expected, bytes read: " +
                                std::to_string(rSb.pos() - lPesStartPos) +
                                " payload size: " + std::to_string(payloadSize));
        return false;
    }
    size_t bytesLeftOfPayload = payloadSize - (rSb.pos() - lPesStartPos);

    lEsFrame.mData->append(rSb.currentData(), bytesLeftOfPayload);
    rSb.skip(bytesLeftOfPayload);

    // Enough data to deliver?
    if (lEsFrame.mExpectedPayloadLength == lEsFrame.mData->size()) {
        if (esOutCallback) {
            lEsFrame.mCompleted = !lEsFrame.mBroken;
            esOutCallback(lEsFrame);
        }
        lEsFrame.reset();
    }

    return true;
}

void MpegTsDemuxer::parsePcr(const mpegts::AdaptationFieldHeader& rAdaptionField, mpegts::SimpleBuffer& rSb) const {
    int bytesRead = 1; // 1 byte for the fields following the length field
    if (rAdaptionField.mPcrFlag == 1) {
        uint64_t lPcr = readPcr(rSb);
        bytesRead += 6; // 6 bytes for the PCR

        if (pcrOutCallback) {
            pcrOutCallback(lPcr);
        }
    }
    // Skip rest of the adaptation field
    rSb.skip(rAdaptionField.mAdaptationFieldLength - bytesRead);
}

bool MpegTsDemuxer::shouldParsePcr(uint16_t pid) const {
    return pcrOutCallback != nullptr && mPcrId != 0 && pid == mPcrId;
}

bool MpegTsDemuxer::checkContinuityCounter(const TsHeader &rTsHeader, uint8_t discontinuityIndicator) {
    uint16_t pid = rTsHeader.mPid;
    if (pid == 0x1FFF) {
        // CC is undefined for null packets
        return false;
    }

    auto it = mCCs.find(pid);
    if (it == mCCs.end()) {
        // First CC on this PID
        mCCs[pid] = rTsHeader.mContinuityCounter;
        return false;
    }

    if (discontinuityIndicator) {
        // First CC after discontinuity
        mCCs[pid] = rTsHeader.mContinuityCounter;
        return false;
    }

    uint8_t expectedCC;
    uint8_t actualCC = rTsHeader.mContinuityCounter;
    if (rTsHeader.hasPayload()) {
        // CC should have been incremented
        expectedCC = (it->second + 1) & 0xF;
    } else {
        // CC should remain the same
        expectedCC = it->second;
    }

    mCCs[pid] = actualCC;

    if (actualCC != expectedCC) {
        if (ccErrorCallback != nullptr) {
            ccErrorCallback(pid, expectedCC, actualCC);
        }
        return true;
    }
    return false;
}

}
