#pragma once

// Prefixes used
// m class member
// p pointer (*)
// r reference (&)
// l local scope

#include "common.h"
#include "ts_packet.h"
#include "simple_buffer.h"

#include <cstdint>
#include <memory>
#include <map>
#include <vector>
#include <functional>
#include <mutex>

namespace mpegts {

// State for a PES optional header that is still missing continuation bytes.
// The optional header (everything covered by PES_header_data_length) can span
// more than one TS packet; until it is complete the bytes are withheld from
// the EsFrame payload.
struct PendingPesOptionalHeader {
    PESHeader mHeader;
    size_t mNeeded = 0;
    std::vector<uint8_t> mBytes;
};

class MpegTsDemuxer final {
public:

    MpegTsDemuxer() = default;

    ~MpegTsDemuxer() = default;

    uint8_t decode(SimpleBuffer &rIn);

    // Signal end of input. Frames still in transit are emitted; a PES optional
    // header that never got its continuation packet is reported as broken.
    void finish();

    // Convenience alias for finish().
    void flush() { finish(); }

    std::function<void(const EsFrame& pEs)> esOutCallback = nullptr;
    std::function<void(uint64_t lPcr)> pcrOutCallback = nullptr;
    std::function<void(LogLevel level, const std::string&)> streamInfoCallback = nullptr;
    std::function<void(uint16_t pid, uint8_t expectedCC, uint8_t actualCC)> ccErrorCallback = nullptr;

    // stream, pid
    const int kPatId = 0x0;
    std::map<uint8_t, int> mStreamPidMap;
    int mPmtId = 0;

    // PAT
    PATHeader mPatHeader;
    bool mPatIsValid = false;

    // PMT
    PMTHeader mPmtHeader;
    bool mPmtIsValid = false;

private:
    // Check that the CC is incremented according to spec. ccErrorCallback is called on error.
    // Returns true when the continuity counter did not match the expected value.
    bool checkContinuityCounter(const TsHeader &rTsHeader, uint8_t discontinuityIndicator);

    // Check that the current position in buffer is pointing to a sync byte and if the buffer is larger than a TS packet,
    // the function checks that the first byte after the TS packet is also a sync byte. Returns true if the buffer is in
    // sync with the TS packet boundaries, otherwise false.
    static bool checkSync(SimpleBuffer& rIn);

    // Parse a TS packet, the input buffer should be aligned to the start of a TS packet and the buffer should be at least
    // 188 bytes long.
    void parseTsPacket(SimpleBuffer& rSb);

    // Parse the adaptation field, will look for PCR values and pass to the pcrOutCallback. Returns true if parsing was
    // successful, otherwise false. The randomAccessIndicator is set to 1 if the packet contains a random access point.
    // ccError is set to true if a continuity counter error was detected for the packet's PID.
    bool parseAdaptationField(const TsHeader& rTsHeader, SimpleBuffer& rSb, size_t bytesLeftInPacket, uint8_t& randomAccessIndicator, bool& ccError);

    // Parse the PAT table
    bool parsePat(const TsHeader& rTsHeader, SimpleBuffer& rSb);

    // Parse the PMT table
    bool parsePmt(const TsHeader& rTsHeader, SimpleBuffer& rSb);

    // Parse the PES data and create EsFrames. The EsFrames are passed to the esOutCallback.
    bool parsePes(const TsHeader& rTsHeader, uint8_t randomAccessIndicator, SimpleBuffer& rSb, size_t payloadSize,
                  bool ccError);

    // Decode the optional PES header fields (PTS/DTS, ESCR, ES_rate, trick
    // mode, additional copy info, CRC, PES_extension incl. PES_private_data
    // and PES_extension_flag_2) from exactly PES_header_data_length bytes.
    // Returns false if the declared flags do not fit the declared length.
    static bool decodeOptionalPesFields(const PESHeader& rHeader, const std::vector<uint8_t>& rBytes, EsFrame& rFrame);

    // True for the MPEG-2 normal video stream_id range (0xE0..0xEF).
    static bool isMpeg2VideoStreamId(uint8_t streamId);

    // Emit the in-transit frame for a PID (if any) and reset it. When
    // broken is true the frame is marked as broken before it is delivered.
    void flushEsFrame(EsFrame& rEsFrame, bool broken);

    // Emit the in-transit frame for a PID because its optional PES header was
    // never completed. The frame is reported as broken and its private data /
    // extension fields are dropped so they cannot leak into the next frame.
    void dropIncompleteOptionalHeader(uint16_t pid);

    // Parse the PCR value from the adaptation field and pass to the pcrOutCallback.
    void parsePcr(const AdaptationFieldHeader& rAdaptionField, SimpleBuffer& rSb) const;

    // Check if the PCR value should be parsed based on the PID and the pcrOutCallback.
    bool shouldParsePcr(uint16_t pid) const;

    // Elementary stream data frames
    std::map<int, EsFrame> mEsFrames;

    // PIDs for which the optional PES header has not been fully received yet.
    // The PES_header_data_length is known but the continuation packet carrying
    // the rest of the header has not arrived.
    std::map<uint16_t, PendingPesOptionalHeader> mPendingOptionalHeader;

    int mPcrId = 0;
    SimpleBuffer mRestData;

    // Continuity counters. Map from PID to current CC value.
    std::unordered_map<uint16_t, uint8_t> mCCs;

    size_t mBytesDroppedToRecoverSync = 0; // Keep track of how many bytes were dropped to recover sync
};

}
