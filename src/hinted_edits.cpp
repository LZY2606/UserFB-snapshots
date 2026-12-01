/*
 * MP4CopyHintedTrack - copy an edited media/hint track pair with
 * edit-occurrence aware sample reference remapping.
 *
 * This file is part of the mp4v2 library.  It is built as part of
 * libmp4v2 and only uses the public MP4v2 C API plus the C++ standard
 * library.
 */

#include <mp4v2/mp4v2.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace mp4v2_hinted_edits {

namespace {

// ---------------------------------------------------------------------------
// Big-endian helpers for the on-disk RTP hint sample format
// (see src/rtphint.cpp for the writer that produces this layout).
// ---------------------------------------------------------------------------

uint16_t rd16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t rd32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void wr16(std::vector<uint8_t>& b, uint32_t off, uint16_t v)
{
    b[off]     = static_cast<uint8_t>((v >> 8) & 0xFF);
    b[off + 1] = static_cast<uint8_t>(v & 0xFF);
}

void wr32(std::vector<uint8_t>& b, uint32_t off, uint32_t v)
{
    b[off]     = static_cast<uint8_t>((v >> 24) & 0xFF);
    b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    b[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    b[off + 3] = static_cast<uint8_t>(v & 0xFF);
}

// Exact a*b/c with overflow checking.  Returns false when c == 0, the
// product does not divide exactly, or the quotient does not fit uint64.
bool mulDivExact(uint64_t a, uint64_t b, uint64_t c, uint64_t* out)
{
    if (c == 0)
        return false;
    const unsigned __int128 product =
        static_cast<unsigned __int128>(a) * static_cast<unsigned __int128>(b);
    if (product % c != 0)
        return false;
    const unsigned __int128 quotient = product / c;
    if (quotient > static_cast<unsigned __int128>(UINT64_MAX))
        return false;
    *out = static_cast<uint64_t>(quotient);
    return true;
}

bool addU64(uint64_t a, uint64_t b, uint64_t* out)
{
    const unsigned __int128 sum =
        static_cast<unsigned __int128>(a) + static_cast<unsigned __int128>(b);
    if (sum > static_cast<unsigned __int128>(UINT64_MAX))
        return false;
    *out = static_cast<uint64_t>(sum);
    return true;
}

// ---------------------------------------------------------------------------
// Plan structures
// ---------------------------------------------------------------------------

struct EditPlan {
    bool     empty;            // empty edit (mediaTime = -1)
    uint64_t movieDuration;   // source elst segmentDuration (source movie ts)
    uint64_t trackDuration;    // same span converted to track (media/hint) ts
    uint64_t dstMovieDuration; // segment duration for the output edit (dst movie ts)
};

struct Occurrence {
    uint32_t editIndex;        // 0-based index into source edits
    uint32_t segFirst;         // first source media sample id (1-based)
    uint32_t segLast;          // last source media sample id (1-based)
    uint32_t newBase;          // output media id of segFirst's copy
    uint64_t outMediaTime;     // mediaTime for the output media edit
    uint64_t trackSpan;        // sum of copied sample durations
};

struct HintSlot {
    bool                blank;
    uint64_t            duration;   // hint track timescale units
    int                 sync;       // sync flag for WriteSample
    std::vector<uint8_t> blob;      // patched hint sample bytes (blank: 4 zero bytes)
};

struct CopyPlan {
    uint32_t srcMovieTs;
    uint32_t dstMovieTs;
    uint32_t trackTs;

    std::vector<EditPlan>  edits;     // one per source edit, in order
    std::vector<Occurrence> occurrences; // one per non-empty edit, in order
    std::vector<HintSlot>  slots;     // one output hint sample per timeline slot

    bool     hasEdits;
    uint64_t tkMovieDuration;         // common tkhd duration for both output tracks
};

// ---------------------------------------------------------------------------
// Hint sample transformation.
//
// The source hint sample bytes are copied verbatim and only same-width
// fields are patched:
//   * every RTP packet sequenceNumber is renumbered with a global counter
//     so the output track's packets are consecutive from zero (u16 wrap);
//   * type-2 sample instructions with trackRefIndex == 0 get their
//     sampleNumber remapped to the new media sample of this edit
//     occurrence;
//   * type-2 instructions with trackRefIndex == 255 (self) get their
//     sampleNumber retargeted to the new hint sample id; the sampleOffset
//     and the trailing embedded bytes are untouched and stay valid.
//
// Anything outside the supported subset is rejected.
// ---------------------------------------------------------------------------

bool transformHintBlob(
    MP4FileHandle srcFile,
    MP4TrackId    srcMedia,
    const uint8_t* src, uint32_t size,
    uint32_t srcHintId,
    uint32_t segFirst, uint32_t segLast,
    uint32_t newBase, uint32_t newHintId,
    uint64_t& globalPacketSeq,
    std::vector<uint8_t>& out)
{
    if (src == NULL || size < 4)
        return false;

    const uint32_t packetCount = rd16(src + 0);
    uint32_t pos = 4; // skip packetCount + reserved

    out.assign(src, src + size);

    for (uint32_t pi = 0; pi < packetCount; ++pi) {
        if (pos + 12 > size)
            return false;

        const uint32_t pktStart = pos;

        // Packet header layout (big endian):
        //   +0  int32  relativeXmitTime
        //   +4  u8     reserved1:2 P:1 X:1 reserved2:4
        //   +5  u8     M:1 payloadType:7
        //   +6  u16    sequenceNumber
        //   +8  u16    reserved3:13 extraFlag:1 bFrame:1 repeat:1
        //   +10 u16    entryCount
        const uint16_t flags16 = rd16(src + pktStart + 8);
        const bool hasExtra = (flags16 & 0x0004u) != 0; // extraFlag bit
        const uint16_t entryCount = rd16(src + pktStart + 10);

        // Renumber the packet sequence field (16-bit wrap is implicit).
        wr16(out, pktStart + 6,
             static_cast<uint16_t>(globalPacketSeq & 0xFFFFu));
        ++globalPacketSeq;

        pos = pktStart + 12;

        // Skip the optional rtpo-style extra information block so that the
        // data entries are located correctly.  The bytes are preserved in
        // the copied blob.
        if (hasExtra) {
            if (pos + 4 > size)
                return false;
            const uint32_t extraLength = rd32(src + pos);
            if (extraLength < 4 ||
                static_cast<uint64_t>(pos) + extraLength > size)
                return false;

            uint32_t ep = pos + 4;
            const uint32_t end = pos + extraLength;
            while (ep + 8 <= end) {
                const uint32_t entryLength = rd32(src + ep);
                if (entryLength < 8 ||
                    static_cast<uint64_t>(ep) + entryLength > end)
                    return false;
                ep += entryLength; // tag (4) + payload
            }
            if (ep != end)
                return false;
            pos = end;
        }

        for (uint16_t ei = 0; ei < entryCount; ++ei) {
            if (pos + 1 > size)
                return false;

            const uint32_t entryStart = pos;
            const uint8_t dataType = src[pos];

            if (dataType == 0) {
                // null data: type(1) + fixed 15-byte pad
                if (entryStart + 16 > size)
                    return false;
                pos = entryStart + 16;
            } else if (dataType == 1) {
                // immediate data: type(1) + count(1) + fixed 14 data bytes
                if (entryStart + 16 > size)
                    return false;
                pos = entryStart + 16;
            } else if (dataType == 2) {
                // sample data:
                //   type(1) trackRefIndex(1) length(u16) sampleNumber(u32)
                //   sampleOffset(u32) bytesPerBlock(u16) samplesPerBlock(u16)
                if (entryStart + 16 > size)
                    return false;

                const uint8_t  refIndex    = src[entryStart + 1];
                const uint16_t length      = rd16(src + entryStart + 2);
                const uint32_t sampleNumber = rd32(src + entryStart + 4);
                const uint32_t sampleOffset = rd32(src + entryStart + 8);
                const uint16_t bytesPerBlock    = rd16(src + entryStart + 12);
                const uint16_t samplesPerBlock = rd16(src + entryStart + 14);

                // Only ordinary contiguous byte references are supported.
                if (bytesPerBlock != 1 || samplesPerBlock != 1)
                    return false;

                if (refIndex == 0) {
                    // Reference to the (new) media track.
                    if (sampleNumber < segFirst || sampleNumber > segLast)
                        return false; // reference leaves this edit occurrence

                    uint64_t newId = static_cast<uint64_t>(newBase) +
                        static_cast<uint64_t>(sampleNumber - segFirst);
                    if (newId > UINT32_MAX)
                        return false;

                    const uint32_t mediaSize =
                        MP4GetSampleSize(srcFile, srcMedia, sampleNumber);
                    if (static_cast<uint64_t>(sampleOffset) + length >
                        static_cast<uint64_t>(mediaSize))
                        return false;

                    wr32(out, entryStart + 4, static_cast<uint32_t>(newId));
                } else if (refIndex == 0xFF) {
                    // Reference to the current hint sample itself.
                    if (sampleNumber != srcHintId)
                        return false; // cross-hint-sample self reference

                    if (static_cast<uint64_t>(sampleOffset) + length >
                        static_cast<uint64_t>(size))
                        return false; // embedded bytes must be inside this blob

                    wr32(out, entryStart + 4, newHintId);
                } else {
                    return false; // reference to another track
                }

                pos = entryStart + 16;
            } else if (dataType == 3) {
                // sample-description instruction: not supported
                return false;
            } else {
                // unknown data entry type
                return false;
            }
        }
    }

    if (pos > size)
        return false;

    return true;
}

bool readHintBlob(MP4FileHandle f, MP4TrackId hint, MP4SampleId id,
                  std::vector<uint8_t>& blob)
{
    uint8_t* bytes = NULL;
    uint32_t size = 0;
    if (!MP4ReadSample(f, hint, id, &bytes, &size))
        return false;
    if (bytes == NULL || size == 0) {
        MP4Free(bytes);
        return false;
    }
    blob.assign(bytes, bytes + size);
    MP4Free(bytes);
    return true;
}

// Find the index (0-based) of the sample whose DTS equals `when`.
bool findSampleAtDts(const std::vector<uint64_t>& dts, uint64_t when,
                     uint32_t* index1)
{
    // dts is monotonically non-decreasing; use a linear scan because the
    // files in scope are small and this keeps the boundary logic obvious.
    for (uint32_t i = 0; i < dts.size(); ++i) {
        if (dts[i] == when) {
            *index1 = i + 1;
            return true;
        }
        if (dts[i] > when)
            break;
    }
    return false;
}

bool buildPlan(MP4FileHandle src, MP4TrackId srcHint, MP4TrackId srcMedia,
               CopyPlan& plan)
{
    // plan.dstMovieTs is supplied by the caller from the destination handle.
    plan.srcMovieTs = MP4GetTimeScale(src);
    plan.trackTs    = MP4GetTrackTimeScale(src, srcMedia);

    if (plan.srcMovieTs == 0 || plan.dstMovieTs == 0 || plan.trackTs == 0)
        return false;
    if (MP4GetTrackTimeScale(src, srcHint) != plan.trackTs)
        return false; // media and hint share one time base in scope

    const uint32_t nMedia = MP4GetTrackNumberOfSamples(src, srcMedia);
    const uint32_t nHint  = MP4GetTrackNumberOfSamples(src, srcHint);
    if (nMedia == 0 || nHint == 0 || nMedia != nHint)
        return false;

    std::vector<uint64_t> mediaDts(nMedia), mediaDur(nMedia);
    std::vector<int>      mediaSync(nMedia);
    std::vector<uint64_t> hintDts(nHint), hintDur(nHint);
    std::vector<int>      hintSync(nHint);

    for (uint32_t i = 0; i < nMedia; ++i) {
        MP4SampleId id = i + 1;
        mediaDts[i]  = MP4GetSampleTime(src, srcMedia, id);
        mediaDur[i]  = MP4GetSampleDuration(src, srcMedia, id);
        mediaSync[i] = MP4GetSampleSync(src, srcMedia, id);
        if (mediaDur[i] == 0 || mediaDts[i] == MP4_INVALID_TIMESTAMP)
            return false;
    }
    for (uint32_t i = 0; i < nHint; ++i) {
        MP4SampleId id = i + 1;
        hintDts[i]  = MP4GetSampleTime(src, srcHint, id);
        hintDur[i]  = MP4GetSampleDuration(src, srcHint, id);
        hintSync[i] = MP4GetSampleSync(src, srcHint, id);
        if (hintDts[i] != mediaDts[i] || hintDur[i] != mediaDur[i])
            return false; // per-sample timing must match
    }

    const uint32_t nEdits = MP4GetTrackNumberOfEdits(src, srcMedia);
    plan.hasEdits = (nEdits > 0);

    uint64_t tkMovie = 0;
    uint64_t copiedDuration = 0; // track units already placed in output media

    // Emits a media occurrence plus its hint slots.  The output hint id
    // for each slot is the running slot count + 1.
    uint32_t nextHintId = 0;
    uint64_t globalSeq = 0;

    auto emitOccurrence = [&](uint32_t editIndex, uint64_t trackSpan,
                              uint32_t segFirst, uint32_t segLast) -> bool {
        Occurrence occ;
        occ.editIndex    = editIndex;
        occ.segFirst     = segFirst;
        occ.segLast      = segLast;
        // newBase = 1 + total media samples copied by earlier occurrences
        uint32_t copiedSamples = 0;
        for (size_t k = 0; k < plan.occurrences.size(); ++k)
            copiedSamples += plan.occurrences[k].segLast -
                             plan.occurrences[k].segFirst + 1;
        occ.newBase      = copiedSamples + 1;
        occ.outMediaTime = copiedDuration;
        occ.trackSpan    = trackSpan;
        plan.occurrences.push_back(occ);

        for (uint32_t s = segFirst; s <= segLast; ++s) {
            ++nextHintId;
            HintSlot slot;
            slot.blank    = false;
            slot.duration = hintDur[s - 1];
            slot.sync     = hintSync[s - 1] != 0 ? 1 : 0;

            std::vector<uint8_t> raw;
            if (!readHintBlob(src, srcHint, s, raw))
                return false;

            std::vector<uint8_t> patched;
            if (!transformHintBlob(src, srcMedia,
                                  raw.empty() ? NULL : &raw[0],
                                  static_cast<uint32_t>(raw.size()),
                                  s, segFirst, segLast,
                                  occ.newBase, nextHintId,
                                  globalSeq, patched))
                return false;

            slot.blob.swap(patched);
            plan.slots.push_back(std::move(slot));

            uint64_t nextCopied = 0;
            if (!addU64(copiedDuration, mediaDur[s - 1], &nextCopied))
                return false;
            copiedDuration = nextCopied;
        }

        // The copied samples' natural durations must sum to the segment span.
        if (copiedDuration - occ.outMediaTime != trackSpan)
            return false;

        return true;
    };

    if (!plan.hasEdits) {
        // No edit list: copy the whole track once, identity mapping.
        EditPlan ep;
        ep.empty = false;
        ep.movieDuration = 0;
        ep.trackDuration = mediaDts[nMedia - 1] + mediaDur[nMedia - 1];
        if (!addU64(mediaDts[nMedia - 1], mediaDur[nMedia - 1],
                    &ep.trackDuration))
            return false;
        ep.dstMovieDuration = 0; // no output edit list
        plan.edits.push_back(ep);

        if (!emitOccurrence(0, ep.trackDuration, 1, nMedia))
            return false;
        plan.tkMovieDuration = 0; // library maintains equal tkhd values
        return true;
    }

    for (uint32_t e = 1; e <= nEdits; ++e) {
        const MP4Timestamp mediaStart =
            MP4GetTrackEditMediaStart(src, srcMedia, e);
        const MP4Duration  movieDur =
            MP4GetTrackEditDuration(src, srcMedia, e);
        const int dwell = MP4GetTrackEditDwell(src, srcMedia, e);

        uint64_t rateValue = 0, reservedValue = 0;
        char propName[160];
        std::snprintf(propName, sizeof(propName),
                      "edts.elst.entries[%u].mediaRate", e - 1);
        if (!MP4GetTrackIntegerProperty(src, srcMedia, propName, &rateValue))
            return false;
        std::snprintf(propName, sizeof(propName),
                      "edts.elst.entries[%u].reserved", e - 1);
        if (!MP4GetTrackIntegerProperty(src, srcMedia, propName,
                                        &reservedValue))
            return false;

        const bool emptyEdit =
            (mediaStart == MP4_INVALID_TIMESTAMP) ||
            (mediaStart == 0xFFFFFFFFULL);

        EditPlan ep;
        ep.movieDuration = static_cast<uint64_t>(movieDur);

        // Convert the edit segment duration from source movie time base to
        // the shared track time base, exactly (no millisecond rounding).
        if (!mulDivExact(ep.movieDuration, plan.trackTs,
                         plan.srcMovieTs, &ep.trackDuration))
            return false;

        // Convert the same span to the destination movie time base.
        if (!mulDivExact(ep.trackDuration, plan.dstMovieTs,
                         plan.trackTs, &ep.dstMovieDuration))
            return false;

        uint64_t nextTk = 0;
        if (!addU64(tkMovie, ep.dstMovieDuration, &nextTk))
            return false;
        tkMovie = nextTk;

        if (emptyEdit) {
            // Empty edit: preserve it and emit one zero-packet hint sample
            // of equal playback duration.
            if (dwell != 0)
                return false; // dwell/rate-0 edits are out of scope
            ep.empty = true;
            plan.edits.push_back(ep);

            ++nextHintId;
            HintSlot blank;
            blank.blank    = true;
            blank.duration = ep.trackDuration;
            blank.sync     = 1;
            blank.blob.assign(4, 0); // packetCount=0, reserved=0
            plan.slots.push_back(std::move(blank));
            continue;
        }

        // Non-empty rate=1 media segment.
        if (dwell != 0 || rateValue != 1 || reservedValue != 0)
            return false; // only plain rate=1 segments are supported

        ep.empty = false;
        plan.edits.push_back(ep);

        const uint64_t segmentStart = static_cast<uint64_t>(mediaStart);
        uint64_t segmentEnd = 0;
        if (!addU64(segmentStart, ep.trackDuration, &segmentEnd))
            return false;

        uint32_t firstId = 0, lastId = 0;
        if (!findSampleAtDts(mediaDts, segmentStart, &firstId))
            return false; // segment start must be a sample DTS boundary
        if (mediaSync[firstId - 1] == 0)
            return false; // segment start must be a sync sample

        // Find the last sample covered by [start, end): its end must equal
        // the segment end exactly.
        for (uint32_t i = firstId - 1; i < nMedia; ++i) {
            if (mediaDts[i] >= segmentEnd)
                break;
            uint64_t sampleEnd = 0;
            if (!addU64(mediaDts[i], mediaDur[i], &sampleEnd))
                return false;
            if (sampleEnd == segmentEnd) {
                lastId = i + 1;
                break;
            }
            if (sampleEnd > segmentEnd)
                return false; // segment ends inside a sample
        }
        if (lastId == 0 || lastId < firstId)
            return false;

        uint64_t spanSum = 0;
        for (uint32_t s = firstId; s <= lastId; ++s) {
            uint64_t next = 0;
            if (!addU64(spanSum, mediaDur[s - 1], &next))
                return false;
            spanSum = next;
        }
        if (spanSum != ep.trackDuration)
            return false;

        if (!emitOccurrence(e - 1, ep.trackDuration, firstId, lastId))
            return false;
    }

    // All-empty input (edits exist but no media segment) is rejected.
    if (plan.occurrences.empty())
        return false;

    plan.tkMovieDuration = tkMovie;

    if (plan.dstMovieTs == 0 || plan.tkMovieDuration > INT64_MAX)
        return false;

    return true;
}

// ---------------------------------------------------------------------------
// Execution: create the output pair only after the whole plan validates.
// ---------------------------------------------------------------------------

bool executePlan(MP4FileHandle src, MP4TrackId srcHint, MP4TrackId srcMedia,
                 MP4FileHandle dst, CopyPlan& plan,
                 MP4TrackId* mediaOut, MP4TrackId* hintOut)
{
    MP4TrackId dstMedia = MP4_INVALID_TRACK_ID;
    MP4TrackId dstHint  = MP4_INVALID_TRACK_ID;

    auto cleanup = [&]() {
        if (dstHint != MP4_INVALID_TRACK_ID)
            (void)MP4DeleteTrack(dst, dstHint);
        if (dstMedia != MP4_INVALID_TRACK_ID)
            (void)MP4DeleteTrack(dst, dstMedia);
        dstHint = MP4_INVALID_TRACK_ID;
        dstMedia = MP4_INVALID_TRACK_ID;
    };

    // 1) Clone the media track (encoding, sample descriptions and config
    //    are carried over by MP4CloneTrack).
    dstMedia = MP4CloneTrack(src, srcMedia, dst, MP4_INVALID_TRACK_ID);
    if (dstMedia == MP4_INVALID_TRACK_ID)
        return false;

    // 2) Copy every media sample occurrence, independently per occurrence.
    for (size_t oi = 0; oi < plan.occurrences.size(); ++oi) {
        const Occurrence& occ = plan.occurrences[oi];
        for (uint32_t s = occ.segFirst; s <= occ.segLast; ++s) {
            if (!MP4CopySample(src, srcMedia, s, dst, dstMedia)) {
                cleanup();
                return false;
            }
        }
    }

    // 3) Rebuild the media edit list: empty edits stay empty; non-empty
    //    edits point at this occurrence's new contiguous sample run.
    if (plan.hasEdits) {
        for (size_t ei = 0; ei < plan.edits.size(); ++ei) {
            const EditPlan& ep = plan.edits[ei];
            MP4Timestamp startTime;
            if (ep.empty) {
                startTime = MP4_INVALID_TIMESTAMP;
            } else {
                // Find the occurrence matching this edit index.  Edits and
                // occurrences are both emitted in source edit order and
                // non-empty edits map 1:1 to occurrences.
                const Occurrence* occ = NULL;
                for (size_t k = 0; k < plan.occurrences.size(); ++k) {
                    if (plan.occurrences[k].editIndex ==
                        static_cast<uint32_t>(ei)) {
                        occ = &plan.occurrences[k];
                        break;
                    }
                }
                if (occ == NULL) {
                    cleanup();
                    return false;
                }
                startTime = static_cast<MP4Timestamp>(occ->outMediaTime);
            }

            MP4EditId newEdit = MP4AddTrackEdit(
                dst, dstMedia, MP4_INVALID_EDIT_ID,
                startTime, static_cast<MP4Duration>(ep.dstMovieDuration),
                false);
            if (newEdit == MP4_INVALID_EDIT_ID) {
                cleanup();
                return false;
            }
        }
    }

    // 4) Clone the hint track with its tref pointing at the new media track
    //    (this also copies the RTP payload description).
    dstHint = MP4CloneTrack(src, srcHint, dst, dstMedia);
    if (dstHint == MP4_INVALID_TRACK_ID) {
        cleanup();
        return false;
    }

    // 5) Write the rebuilt hint samples in timeline order.
    for (size_t i = 0; i < plan.slots.size(); ++i) {
        const HintSlot& slot = plan.slots[i];
        if (!MP4WriteSample(dst, dstHint,
                            slot.blob.empty() ? NULL : &slot.blob[0],
                            static_cast<uint32_t>(slot.blob.size()),
                            static_cast<MP4Duration>(slot.duration),
                            0, slot.sync != 0)) {
            cleanup();
            return false;
        }
    }

    // 6) Both output tracks share the movie timeline duration in the
    //    destination movie time base.  The media mdhd excludes gaps while
    //    the hint mdhd includes the blank samples; the tkhd durations are
    //    forced to the common presentation duration.
    if (plan.hasEdits) {
        const int64_t tk = static_cast<int64_t>(plan.tkMovieDuration);
        if (!MP4SetTrackIntegerProperty(dst, dstMedia, "tkhd.duration", tk) ||
            !MP4SetTrackIntegerProperty(dst, dstHint, "tkhd.duration", tk)) {
            cleanup();
            return false;
        }
    }

    *mediaOut = dstMedia;
    *hintOut = dstHint;
    return true;
}

bool CopyHintedTrackImpl(MP4FileHandle src, MP4TrackId srcHint,
                         MP4FileHandle dst,
                         MP4TrackId* mediaOut, MP4TrackId* hintOut)
{
    if (!MP4_IS_VALID_FILE_HANDLE(src) ||
        !MP4_IS_VALID_FILE_HANDLE(dst) ||
        src == dst)
        return false;
    if (!MP4_IS_VALID_TRACK_ID(srcHint))
        return false;

    const char* hintType = MP4GetTrackType(src, srcHint);
    if (hintType == NULL || !MP4_IS_HINT_TRACK_TYPE(hintType))
        return false;

    MP4TrackId srcMedia = MP4GetHintTrackReferenceTrackId(src, srcHint);
    if (!MP4_IS_VALID_TRACK_ID(srcMedia))
        return false;

    const char* mediaType = MP4GetTrackType(src, srcMedia);
    if (mediaType == NULL || !MP4_IS_VIDEO_TRACK_TYPE(mediaType))
        return false;

    const char* dataName = MP4GetTrackMediaDataName(src, srcMedia);
    if (dataName == NULL ||
        (std::strcmp(dataName, "avc1") != 0 &&
         std::strcmp(dataName, "mp4v") != 0))
        return false;

    // Exactly one sample description on each track (input scope).
    uint64_t sdCount = 0;
    if (!MP4GetTrackIntegerProperty(src, srcMedia,
                                   "mdia.minf.stbl.stsd.entryCount",
                                   &sdCount) || sdCount != 1)
        return false;
    if (!MP4GetTrackIntegerProperty(src, srcHint,
                                   "mdia.minf.stbl.stsd.entryCount",
                                   &sdCount) || sdCount != 1)
        return false;

    CopyPlan plan;
    plan.dstMovieTs = MP4GetTimeScale(dst);
    if (plan.dstMovieTs == 0)
        return false;

    // Preflight: parse, validate and build the complete plan (including
    // patched hint blobs) before touching the destination file.
    if (!buildPlan(src, srcHint, srcMedia, plan))
        return false;

    return executePlan(src, srcHint, srcMedia, dst, plan,
                       mediaOut, hintOut);
}

} // namespace

} // namespace mp4v2_hinted_edits

extern "C" bool MP4CopyHintedTrack(
    MP4FileHandle src, MP4TrackId srcHint,
    MP4FileHandle dst, MP4TrackId* mediaOut, MP4TrackId* hintOut)
{
    if (mediaOut != NULL)
        *mediaOut = MP4_INVALID_TRACK_ID;
    if (hintOut != NULL)
        *hintOut = MP4_INVALID_TRACK_ID;
    if (mediaOut == NULL || hintOut == NULL)
        return false;

    try {
        return mp4v2_hinted_edits::CopyHintedTrackImpl(
            src, srcHint, dst, mediaOut, hintOut);
    } catch (...) {
        return false;
    }
}
