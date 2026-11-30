/*
 * Copyright (C) 2016 Bilibili. All Rights Reserved.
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

const MAX_CANDIDATES = 8;
const MAX_NALU_PER_CANDIDATE = 32;
const MAX_READ_SIZE = 16;

const FLV_TAG_TYPE_VIDEO = 9;
const AVC_CODEC_ID = 7;
const AVC_PACKET_TYPE_NALU = 1;
const AVC_NALU_TYPE_IDR = 5;

function isFiniteNumber(value) {
    return typeof value === 'number' && isFinite(value);
}

function normalizeRead(read, size) {
    if (read == null) {
        return null;
    }
    if (typeof read.byteLength !== 'number' || read.byteLength !== size) {
        // Short read or truncated range: the candidate can't be verified.
        return null;
    }
    if (read instanceof Uint8Array) {
        return read;
    }
    if (typeof ArrayBuffer !== 'undefined' && ArrayBuffer.isView(read)) {
        return new Uint8Array(read.buffer, read.byteOffset, read.byteLength);
    }
    if (typeof ArrayBuffer !== 'undefined' && read instanceof ArrayBuffer) {
        return new Uint8Array(read);
    }
    return null;
}

async function readExact(readAt, offset, size) {
    if (offset < 0 || size <= 0 || size > MAX_READ_SIZE) {
        return null;
    }
    try {
        let data = await readAt(offset, size);
        return normalizeRead(data, size);
    } catch (error) {
        return null;
    }
}

function readUInt32BE(bytes) {
    return (bytes[0] << 24) | (bytes[1] << 16) | (bytes[2] << 8) | bytes[3];
}

// Verify that a complete AVC video tag lives at `offset`, that every inspected
// NALU is structurally sane, and that at least one of them is an IDR slice.
// The index time is cross-checked against the tag's DTS so that another
// legitimate IDR in the same file can't be mistaken for the requested one.
async function verifyVideoTag(offset, expectedTime, fileSize, timestampBase, readAt) {
    if (!Number.isInteger(offset) || offset < 0) {
        return false;
    }

    // 11-byte FLV tag header
    let header = await readExact(readAt, offset, 11);
    if (header == null) {
        return false;
    }

    if (header[0] !== FLV_TAG_TYPE_VIDEO) {
        return false;
    }

    let dataSize = (header[1] << 16) | (header[2] << 8) | header[3];
    let bodyStart = offset + 11;
    let tagEnd = bodyStart + dataSize;

    // Complete tag body plus its trailing PreviousTagSize must fit the file.
    if (dataSize < 10 || tagEnd + 4 > fileSize) {
        return false;
    }

    // FLV timestamp: TimestampUI24 (LSB first at bytes 4..6) followed by the
    // 8-bit TimestampExtended at byte 7.
    let timestamp = ((header[6] | (header[5] << 8) |
                      (header[4] << 16) | (header[7] << 24)) >>> 0);
    let dts = timestampBase + timestamp;
    if (Math.abs(dts - expectedTime) > 1) {
        return false;
    }

    // VideoData: FrameType(4) + CodecID(4). FrameType alone is not trusted.
    let videoData = await readExact(readAt, bodyStart, 1);
    if (videoData == null || (videoData[0] & 0x0F) !== AVC_CODEC_ID) {
        return false;
    }

    // AVCPacketType: 1 means AVCDecoderConfigurationRecord is absent and the
    // payload is a sequence of NALUs.
    let packetType = await readExact(readAt, bodyStart + 1, 1);
    if (packetType == null || packetType[0] !== AVC_PACKET_TYPE_NALU) {
        return false;
    }

    // PreviousTagSize of the candidate tag must match its actual byte length.
    let tail = await readExact(readAt, tagEnd, 4);
    if (tail == null) {
        return false;
    }
    if (readUInt32BE(tail) !== 11 + dataSize) {
        return false;
    }

    // Walk the NALUs using their 4-byte length fields. Only header bytes are
    // read; a large frame is never loaded as a whole.
    let position = bodyStart + 5;  // VideoData + AVCPacketType + CompositionTime
    let remaining = dataSize - 5;
    let hasIDR = false;
    let checked = 0;

    while (remaining > 0 && checked < MAX_NALU_PER_CANDIDATE) {
        if (remaining < 4) {
            return false;  // truncated NALU length field
        }

        let lengthBytes = await readExact(readAt, position, 4);
        if (lengthBytes == null) {
            return false;
        }

        let naluSize = readUInt32BE(lengthBytes) >>> 0;
        if (naluSize < 1 || naluSize > remaining - 4) {
            return false;
        }

        let naluHeader = await readExact(readAt, position + 4, 1);
        if (naluHeader == null) {
            return false;
        }
        if ((naluHeader[0] & 0x80) !== 0) {
            return false;  // forbidden_zero_bit must be cleared
        }

        let naluType = naluHeader[0] & 0x1F;
        if (naluType === AVC_NALU_TYPE_IDR) {
            hasIDR = true;
        }

        position += 4 + naluSize;
        remaining -= 4 + naluSize;
        checked++;
    }

    return hasIDR;
}

/**
 * Verify candidate keyframe positions from an AMF keyframes table and return
 * the first usable one. The table carries program timestamps (milliseconds)
 * and byte positions; `timestampBase` is the current segment's timestamp base.
 *
 * Candidates are the most recent (at most 8) entries whose time is not later
 * than `milliseconds`; for each one `fileposition` is tried first and then
 * `fileposition + 4` (some muxers point at the PreviousTagSize instead of the
 * tag header).
 *
 * Returns {index, milliseconds, fileposition} or null.
 */
export async function planVerifiedSeek(table, milliseconds, fileSize, readAt, timestampBase = 0) {
    if (table == null || !Array.isArray(table.times) || !Array.isArray(table.filepositions)) {
        return null;
    }
    if (typeof readAt !== 'function') {
        return null;
    }
    if (!isFiniteNumber(milliseconds) || !isFiniteNumber(fileSize)) {
        return null;
    }

    let size = Math.floor(fileSize);
    if (size <= 0) {
        return null;
    }

    let base = isFiniteNumber(timestampBase) ? timestampBase : 0;
    let times = table.times;
    let positions = table.filepositions;
    let length = Math.min(times.length, positions.length);
    if (length === 0) {
        return null;
    }

    // Collect the nearest candidates at or before the target. Scanning from
    // the end matches the AMF order for equal timestamps: later entries first.
    let candidates = [];
    for (let i = length - 1; i >= 0 && candidates.length < MAX_CANDIDATES; i--) {
        let time = times[i];
        if (!isFiniteNumber(time) || time > milliseconds) {
            continue;
        }
        candidates.push(i);
    }

    for (let i = 0; i < candidates.length; i++) {
        let index = candidates[i];
        let expectedTime = times[index];
        let fileposition = positions[index];
        if (!isFiniteNumber(fileposition)) {
            continue;
        }

        let offset = Math.floor(fileposition);
        if (offset < 0) {
            continue;
        }

        let verifiedOffset = null;
        for (let j = 0; j < 2; j++) {
            let tryOffset = offset + j * 4;
            if (await verifyVideoTag(tryOffset, expectedTime, size, base, readAt)) {
                verifiedOffset = tryOffset;
                break;
            }
        }

        if (verifiedOffset != null) {
            return {
                index: index,
                milliseconds: expectedTime,
                fileposition: verifiedOffset
            };
        }
    }

    return null;
}
