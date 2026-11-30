/*
 * Copyright (C) 2016 Bilibili. All Rights Reserved.
 *
 * @author zheng qian <xqq@xqq.im>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Optional verification path for VOD FLV seeks.
//
// AMF keyframes tables may be stale after the file was edited: a listed
// position can land on a PreviousTagSize, an ordinary (non-keyframe) video
// tag or even an AVC sequence header. Jumping there directly makes the
// decoder wait for the next real IDR. This module confirms candidates with
// a handful of small ranged reads instead of trusting the table blindly.
//
// Only AVC (FLV codec id 7) with 4-byte NALU length fields is considered.

const FLV_TAG_HEADER_SIZE = 11;        // tagType(1) + dataSize(3) + ts(4) + streamId(3)
const PREV_TAG_SIZE_FIELD = 4;
const VIDEO_TAG_TYPE = 9;
const AVC_CODEC_ID = 7;
const AVC_PACKET_TYPE_NALU = 1;
const NALU_LENGTH_SIZE = 4;
const NALU_TYPE_IDR = 5;

const MAX_CANDIDATES = 8;              // nearest entries not later than the target
const MAX_READ_SIZE = 16;              // never read more than 16 bytes at once
const MAX_NALU_PER_TAG = 32;
const POSITION_ALIAS_OFFSET = 4;       // fileposition may point at PreviousTagSize
const MAX_DTS_DRIFT_MS = 1;

function readU24BE(array, offset) {
    return ((array[offset] << 16) | (array[offset + 1] << 8) | array[offset + 2]) >>> 0;
}

function readU32BE(array, offset) {
    return ((array[offset] << 24) |
            (array[offset + 1] << 16) |
            (array[offset + 2] << 8) |
            array[offset + 3]) >>> 0;
}

// FLV tag timestamp: Timestamp(24b, bytes 4..6) + TimestampExtended (byte 7)
function readFlvTimestamp(header) {
    return header[6] | (header[5] << 8) | (header[4] << 16) | (header[7] << 24);
}

// Read exactly `size` bytes; a short read, missing data or a thrown error
// are all reported as failure so the caller can move on to an earlier entry.
async function readExact(readAt, offset, size) {
    if (size > MAX_READ_SIZE || size <= 0 || offset < 0) {
        return null;
    }
    let chunk;
    try {
        chunk = await readAt(offset, size);
    } catch (e) {
        return null;
    }
    if (!(chunk instanceof Uint8Array) || chunk.byteLength !== size) {
        return null;
    }
    return chunk;
}

// Verify one candidate position. The whole tag must stay inside the file,
// the PreviousTagSize footer must match the real tag byte length, the tag
// has to be an AVC NALU packet whose DTS matches this table entry, and at
// least one NALU has to be an IDR (frameType alone is not trustworthy).
async function verifyCandidate(readAt, fileSize, position, expectedMs, timestampBase) {
    if (!Number.isFinite(position) || position < 0 ||
        position + FLV_TAG_HEADER_SIZE > fileSize) {
        return false;
    }

    let header = await readExact(readAt, position, FLV_TAG_HEADER_SIZE);
    if (header == null) {
        return false;
    }

    let tagType = header[0];
    let dataSize = readU24BE(header, 1);
    let dts = readFlvTimestamp(header);
    let streamId = readU24BE(header, 8);

    if (tagType !== VIDEO_TAG_TYPE || dataSize < 5 || streamId !== 0) {
        return false;
    }

    let tagLength = FLV_TAG_HEADER_SIZE + dataSize + PREV_TAG_SIZE_FIELD;
    if (position + tagLength > fileSize) {
        return false;
    }

    // VideoTagBody: FrameType(4b)/CodecID(4b), then AVCPacketType(1) + CTS(3)
    let videoHead = await readExact(readAt, position + FLV_TAG_HEADER_SIZE, 5);
    if (videoHead == null) {
        return false;
    }

    let codecId = videoHead[0] & 0x0F;
    let avcPacketType = videoHead[1];
    if (codecId !== AVC_CODEC_ID || avcPacketType !== AVC_PACKET_TYPE_NALU) {
        return false;
    }

    // Reject another legitimate IDR that happens to live at this coordinate
    // but belongs to a different point on the program timeline.
    let programDts = timestampBase + dts;
    if (Math.abs(programDts - expectedMs) > MAX_DTS_DRIFT_MS) {
        return false;
    }

    // PreviousTagSize footer, must equal the actual tag length (11 + dataSize)
    let footerOffset = position + FLV_TAG_HEADER_SIZE + dataSize;
    let footer = await readExact(readAt, footerOffset, PREV_TAG_SIZE_FIELD);
    if (footer == null || readU32BE(footer, 0) !== FLV_TAG_HEADER_SIZE + dataSize) {
        return false;
    }

    // Walk NALUs via their 4-byte length prefixes, reading only headers.
    let naluOffset = position + FLV_TAG_HEADER_SIZE + 5;  // first NALU length field
    let remaining = dataSize - 5;
    let hasIDR = false;

    for (let i = 0; i < MAX_NALU_PER_TAG && remaining > 0; i++) {
        if (remaining < NALU_LENGTH_SIZE) {
            return false;  // truncated length field
        }

        let lengthBytes = await readExact(readAt, naluOffset, NALU_LENGTH_SIZE + 1);
        if (lengthBytes == null) {
            return false;
        }

        let naluSize = readU32BE(lengthBytes, 0);
        if (naluSize <= 0 || naluSize > remaining - NALU_LENGTH_SIZE) {
            return false;  // length runs past the tag body: malformed
        }

        let naluType = lengthBytes[NALU_LENGTH_SIZE] & 0x1F;
        if (naluType === NALU_TYPE_IDR) {
            hasIDR = true;
        }

        naluOffset += NALU_LENGTH_SIZE + naluSize;
        remaining -= NALU_LENGTH_SIZE + naluSize;
    }

    return hasIDR && remaining === 0;
}

// Pick up to the eight nearest table entries not later than the target.
// Times are non-decreasing and, for equal times, entries later in the list
// are tried first (so walk backwards from the floor index).
function selectCandidates(table, milliseconds) {
    let times = table.times;
    let positions = table.filepositions;
    let candidates = [];

    for (let i = times.length - 1; i >= 0 && candidates.length < MAX_CANDIDATES; i--) {
        if (times[i] <= milliseconds) {
            candidates.push({
                index: i,
                milliseconds: times[i],
                fileposition: positions[i]
            });
        }
    }

    return candidates;
}

/**
 * Verify AMF keyframe candidates through ranged reads and return the first
 * position that really starts a decodable AVC IDR video tag.
 *
 * @param {Object} table {times, filepositions}, program timeline in ms
 * @param {number} milliseconds target seek time (program timeline, ms)
 * @param {number} fileSize known length of the segment file
 * @param {Function} readAt async (offset, size) => Uint8Array
 * @param {number} timestampBase segment timestamp base, in ms
 * @return {Promise<Object|null>} {index, milliseconds, fileposition} or null
 */
export async function planVerifiedSeek(table, milliseconds, fileSize, readAt, timestampBase = 0) {
    if (table == null || !Array.isArray(table.times) || !Array.isArray(table.filepositions) ||
        table.times.length === 0 || table.times.length !== table.filepositions.length ||
        typeof readAt !== 'function' ||
        !Number.isFinite(fileSize) || fileSize <= 0) {
        return null;
    }

    let candidates = selectCandidates(table, milliseconds);

    for (let candidate of candidates) {
        let expectedMs = candidate.milliseconds;

        // Stale tables often point 4 bytes early, at the PreviousTagSize of
        // the preceding tag; try the listed position first, then its alias.
        for (let aliasOffset of [0, POSITION_ALIAS_OFFSET]) {
            let position = candidate.fileposition + aliasOffset;

            let ok = false;
            try {
                ok = await verifyCandidate(readAt, fileSize, position, expectedMs, timestampBase);
            } catch (e) {
                ok = false;
            }

            if (ok) {
                return {
                    index: candidate.index,
                    milliseconds: candidate.milliseconds,
                    fileposition: position
                };
            }
        }
    }

    return null;
}

export default planVerifiedSeek;
