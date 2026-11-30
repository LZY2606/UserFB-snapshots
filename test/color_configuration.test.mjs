// Regression tests for AVC SPS video signal colour description propagation:
// demuxed SPS -> avcC + videoColorConfig metadata -> avc1/colr (nclx) in the
// fMP4 initialization segment, including generation changes at config boundaries.
import assert from 'node:assert/strict';

globalThis.self = globalThis;

const { default: FLVDemuxer } = await import('../src/demux/flv-demuxer.js');
const { default: MP4Remuxer } = await import('../src/remux/mp4-remuxer.js');

// ---------------------------------------------------------------------------
// Fixed AVC sequence parameter sets. All use profile 66, level 3.0, 16x16,
// one SPS id, and differ only in their VUI video signal fields.
// ---------------------------------------------------------------------------
const SPS = {
    // No VUI at all: no video signal declared.
    legacyNoVui: '6742001ef4f410',
    // VUI present, video_signal_type_present_flag = 0.
    vuiWithoutSignal: '6742001ef4f410',
    // video_signal_type_present: format 5, limited range, primaries/transfer/matrix 1/1/1.
    bt709Limited: '6742001ef4f4d404040480',
    // format 5, full range, BT.2020 primaries / PQ transfer / BT.2020 matrix.
    bt2020PqFull: '6742001ef4f4dc24402480',
    // format 5, full range, no colour_description fields.
    signalNoColourFull: '6742001ef4f4d880',
    // format 5, limited range, no colour_description fields.
    signalNoColourLimited: '6742001ef4f4d080',
    // format 5, limited range, colour_description present with 2/2/2 unspecified.
    explicitUnspecifiedLimited: '6742001ef4f4d408080880',
    // format 5, full range, BT.709 primaries.
    bt709Full: '6742001ef4f4dc04040480'
};

const PPS = '68ce3c80';

// AVCDecoderConfigurationRecord: version 1, profile 66, level 30,
// lengthSizeMinusOne 3, one SPS, one PPS.
function avcC(...spsHexList) {
    const parts = [0x01, 0x42, 0x00, 0x1e, 0xff, 0xe0 | spsHexList.length];
    for (const hex of spsHexList) {
        const bytes = Buffer.from(hex, 'hex');
        const len = bytes.length;
        parts.push((len >> 8) & 0xff, len & 0xff);
        parts.push(...bytes);
    }
    const pps = Buffer.from(PPS, 'hex');
    parts.push(0x01, (pps.length >> 8) & 0xff, pps.length & 0xff, ...pps);
    return new Uint8Array(parts);
}

// ---------------------------------------------------------------------------
// Minimal FLV muxer for the tags we need, fixed rather than random.
// ---------------------------------------------------------------------------
function be32(n) {
    return [(n >>> 24) & 0xff, (n >>> 16) & 0xff, (n >>> 8) & 0xff, n & 0xff];
}

function tag(type, timestamp, body) {
    const size = body.length;
    return new Uint8Array([
        type,
        (size >> 16) & 0xff, (size >> 8) & 0xff, size & 0xff,
        (timestamp >> 16) & 0xff, (timestamp >> 8) & 0xff, timestamp & 0xff, (timestamp >> 24) & 0xff,
        0x00, 0x00, 0x00,
        ...body,
        ...be32(11 + size)
    ]);
}

function configTag(timestamp, record) {
    // frameType 1 (key) | codecId 7 (AVC), AVCPacketType 0, composition time 0
    return tag(9, timestamp, [0x17, 0x00, 0x00, 0x00, 0x00, ...record]);
}

function frameTag(timestamp, keyframe) {
    // One NALU: 4-byte length + header byte (IDR 0x65 / non-IDR 0x41) + payload
    return tag(9, timestamp, [
        keyframe ? 0x17 : 0x27,
        0x01,
        0x00, 0x00, 0x00,  // composition time
        0x00, 0x00, 0x00, 0x02, keyframe ? 0x65 : 0x41, 0x80
    ]);
}

function flv(tags) {
    const header = [0x46, 0x4c, 0x56, 0x01, 0x01, 0, 0, 0, 9, 0, 0, 0, 0];
    return new Uint8Array(header.concat(...tags.map(t => [...t])));
}

// ---------------------------------------------------------------------------
// ISO BMFF box reader (Node standard library only through Buffer).
// ---------------------------------------------------------------------------
const CONTAINER_CHILD_OFFSET = {
    moov: 0, trak: 0, mdia: 0, minf: 0, stbl: 0, avc1: 78, stsd: 8
};

function readBoxes(buf, start, end) {
    const result = [];
    let offset = start;
    while (offset + 8 <= end) {
        const size = buf.readUInt32BE(offset);
        const type = buf.toString('latin1', offset + 4, offset + 8);
        if (size < 8 || offset + size > end) {
            break;
        }
        result.push({ type, start: offset, end: offset + size });
        offset += size;
    }
    return result;
}

function findBoxes(buf, type, start = 0, end = buf.length) {
    const found = [];
    for (const box of readBoxes(buf, start, end)) {
        if (box.type === type) {
            found.push(box);
        }
        if (Object.prototype.hasOwnProperty.call(CONTAINER_CHILD_OFFSET, box.type)) {
            const bodyStart = box.start + 8 + CONTAINER_CHILD_OFFSET[box.type];
            found.push(...findBoxes(buf, type, bodyStart, box.end));
        }
    }
    return found;
}

function readColr(buf) {
    const boxes = findBoxes(buf, 'colr');
    return boxes.map(box => ({
        colourType: buf.toString('latin1', box.start + 8, box.start + 12),
        colourPrimaries: buf.readUInt16BE(box.start + 12),
        transferCharacteristics: buf.readUInt16BE(box.start + 14),
        matrixCoefficients: buf.readUInt16BE(box.start + 16),
        fullRangeFlag: (buf.readUInt8(box.start + 18) & 0x80) >> 7,
        boxLength: box.end - box.start
    }));
}

// ---------------------------------------------------------------------------
// Drive one FLV byte stream through FLVDemuxer -> MP4Remuxer and capture the
// init/media segments in emission order.
// ---------------------------------------------------------------------------
function drive(tags) {
    const events = [];
    const errors = [];
    const init = [];

    const probe = FLVDemuxer.probe(flv([]).buffer);
    assert.ok(probe.match, 'FLV probe must match');

    const demuxer = new FLVDemuxer(probe, {});
    const remuxer = new MP4Remuxer({ isLive: false });

    demuxer.onError = (type, info) => errors.push([type, info]);
    demuxer.onMediaInfo = () => {};
    demuxer.bindDataSource({ onDataArrival: () => {} });
    remuxer.bindDataSource(demuxer);

    remuxer.onInitSegment = (type, segment) => {
        init.push(Buffer.from(segment.data));
        events.push({ kind: 'init', type });
    };
    remuxer.onMediaSegment = (type, segment) => {
        events.push({
            kind: 'media',
            type,
            beginDts: segment.info.beginDts,
            endDts: segment.info.endDts,
            beginPts: segment.info.beginPts,
            endPts: segment.info.endPts,
            sampleCount: segment.sampleCount,
            data: Buffer.from(segment.data)
        });
    };

    demuxer.parseChunks(flv(tags).buffer, 0);
    remuxer.flushStashedSamples();

    return { events, errors, init };
}

function mediaEvents(result) {
    return result.events.filter(e => e.kind === 'media');
}

function assertVideoSampleIntegrity(check, result) {
    const media = mediaEvents(result);
    check(media.length > 0, 'video media segments must be emitted');
    let lastEnd = null;
    for (const segment of media) {
        check(segment.type === 'video', 'media segment must be video');
        check(segment.sampleCount >= 1, 'each media segment must carry at least one sample');
        const moofSize = segment.data.readUInt32BE(0);
        check(segment.data.toString('latin1', 4, 8) === 'moof', 'segment must start with moof');
        check(segment.data.toString('latin1', moofSize + 4, moofSize + 8) === 'mdat',
            'moof must be followed by mdat');
        if (lastEnd !== null) {
            check(segment.beginDts >= lastEnd, 'decode timestamps must not move backwards');
        }
        lastEnd = segment.endDts;
    }
    return media;
}

export const cases = {
    // The tests only cover code paths this change touches; the legacy path has to
    // keep working exactly as before.
    async legacy(check) {
        // 1. No SPS video signal: no colr box, no colour guess from resolution.
        const legacy = drive([
            configTag(0, avcC(SPS.legacyNoVui)),
            frameTag(40, true),
            frameTag(80, false)
        ]);
        check(legacy.errors.length === 0, 'legacy input must not raise demux errors');
        check(legacy.init.length === 1, 'legacy input must emit exactly one init segment');
        const legacyInit = legacy.init[0];
        check(readColr(legacyInit).length === 0, 'no colr when video signal is absent');
        check(findBoxes(legacyInit, 'avcC').length === 1, 'avcC must still be present in avc1');
        const legacyMedia = assertVideoSampleIntegrity(check, legacy);
        check(legacyMedia.length === 2, 'legacy input keeps its two media fragments');

        // 2. VUI without video signal_type_present: also no colr.
        const noSignal = drive([
            configTag(0, avcC(SPS.vuiWithoutSignal)),
            frameTag(40, true),
            frameTag(80, false)
        ]);
        check(noSignal.errors.length === 0, 'VUI without video signal must not error');
        check(readColr(noSignal.init[0]).length === 0,
            'no colr when VUI has no video signal declaration');

        // 3. The original remux path is untouched: keyframe positions and
        //    timestamps survive.
        const keyframe = mediaEvents(legacy)[0];
        check(keyframe.sampleCount === 1, 'first legacy fragment carries one sample');
        check(keyframe.beginDts === 0 && keyframe.beginPts === 0,
            'legacy timestamps start at 0');
        // The second legacy fragment resumes at the decoded end of the first.
        const second = mediaEvents(legacy)[1];
        check(second.beginDts === 40, 'legacy dts continues at 40');
        check(second.beginPts === 40, 'legacy pts continues at 40 for zero CTS');
    },

    async conversion(check) {
        // A BT.709 limited-range sequence followed by BT.2020/PQ full-range.
        const result = drive([
            configTag(0, avcC(SPS.bt709Limited)),
            frameTag(40, true),
            frameTag(80, false),
            frameTag(120, false),
            configTag(120, avcC(SPS.bt2020PqFull)),
            frameTag(160, true),
            frameTag(200, false)
        ]);

        check(result.errors.length === 0, 'colour conversion must not raise demux errors');
        check(result.init.length === 2, 'a real colour change must emit a new init segment');

        // New init carries BT.2020/PQ/full-range as nclx.
        const newColr = readColr(result.init[1]);
        check(newColr.length === 1, 'new init must carry exactly one colr box');
        check(newColr[0].colourType === 'nclx', 'colr must use the nclx colour type');
        check(newColr[0].colourPrimaries === 9, 'primaries must be BT.2020 (9)');
        check(newColr[0].transferCharacteristics === 16, 'transfer must be PQ (16)');
        check(newColr[0].matrixCoefficients === 9, 'matrix must be BT.2020 non-constant (9)');
        check(newColr[0].fullRangeFlag === 1, 'full range flag must be set');
        check(newColr[0].boxLength === 19, 'nclx colr box must be 19 bytes (8 + 4 + 7)');

        // Old init still describes the old colour.
        const oldColr = readColr(result.init[0]);
        check(oldColr.length === 1, 'old init keeps exactly one colr box');
        check(oldColr[0].colourPrimaries === 1 && oldColr[0].transferCharacteristics === 1 &&
            oldColr[0].matrixCoefficients === 1 && oldColr[0].fullRangeFlag === 0,
            'old init must describe BT.709 limited range');
        check(result.init[0].equals(result.init[1]) === false,
            'the two init segments must differ');

        // Ordering: the pending last frame of the old configuration is released
        // before the new init segment, and media after it uses the new config.
        const kinds = result.events.map(e => e.kind);
        const secondInitAt = kinds.lastIndexOf('init');
        check(secondInitAt > 0, 'new init must not be the first event');
        check(kinds[secondInitAt - 1] === 'media', 'old-config media must precede the new init');
        const oldWrapUp = result.events[secondInitAt - 1];
        check(oldWrapUp.type === 'video' && oldWrapUp.sampleCount === 1,
            'the frame waiting at the boundary is flushed under the old config');
        const afterInit = result.events.slice(secondInitAt + 1);
        check(afterInit.length > 0 && afterInit.every(e => e.kind === 'media'),
            'new init is followed only by media');

        // Sample data, keyframe location and timestamps are preserved.
        const media = assertVideoSampleIntegrity(check, result);
        const boundary = media.find(segment => segment.beginDts === 80);
        check(boundary !== undefined, 'a media fragment must start at the config boundary');
        check(boundary.endDts === 121 && boundary.beginPts === 80,
            'the boundary fragment keeps the original last frame timestamps');
        // The IDR in the new configuration is still a sync point.
        const newConfigSegment = media.find(segment => segment.beginDts === 121);
        check(newConfigSegment !== undefined,
            'first fragment of the new configuration must remain at dts 121');
    },

    async boundaries(check) {
        // 1. Two SPS with different colour descriptions conflict: the candidate
        //    configuration is rejected and the previous one keeps playing.
        const conflict = drive([
            configTag(0, avcC(SPS.bt709Limited)),
            frameTag(40, true),
            frameTag(80, false),
            configTag(120, avcC(SPS.bt709Limited, SPS.bt2020PqFull)),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(conflict.init.length === 1, 'conflicting configuration must not emit a new init');
        check(readColr(conflict.init[0])[0].colourPrimaries === 1,
            'previous colour configuration stays active after a conflict');
        check(mediaEvents(conflict).length > 0, 'previous media keeps flowing after a conflict');

        // 2. Declared and undeclared SPS mixed in one record also conflicts.
        const mixed = drive([
            configTag(0, avcC(SPS.bt709Limited)),
            frameTag(40, true),
            frameTag(80, false),
            configTag(120, avcC(SPS.bt709Limited, SPS.legacyNoVui)),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(mixed.init.length === 1, 'declared/undeclared mix must not emit a new init');

        // 3. Missing detailed colour fields compare as three unspecified values:
        //    inside one record, an implicit and an explicit 2/2/2 description
        //    agree and the configuration is accepted.
        const equalUnspecified = drive([
            configTag(0, avcC(SPS.signalNoColourLimited, SPS.explicitUnspecifiedLimited)),
            frameTag(40, true),
            frameTag(80, false)
        ]);
        check(equalUnspecified.errors.length === 0,
            'implicit and explicit 2/2/2 must not conflict');
        check(equalUnspecified.init.length === 1,
            'a single accepted configuration emits one init');
        const unspecifiedColr = readColr(equalUnspecified.init[0]);
        check(unspecifiedColr.length === 1, 'accepted record emits colr');
        check(unspecifiedColr[0].colourPrimaries === 2 &&
            unspecifiedColr[0].transferCharacteristics === 2 &&
            unspecifiedColr[0].matrixCoefficients === 2 &&
            unspecifiedColr[0].fullRangeFlag === 0,
            'the shared unspecified description and range are written');

        // An implicit 2/2/2 description conflicting with a real one is rejected
        // when both sit in the same record.
        const unspecifiedVsReal = drive([
            configTag(0, avcC(SPS.bt2020PqFull)),
            frameTag(40, true),
            frameTag(80, false),
            configTag(120, avcC(SPS.bt709Limited, SPS.signalNoColourLimited)),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(unspecifiedVsReal.init.length === 1,
            'unspecified description conflicts with a real one within a record');

        // 4. Sending the exact same configuration again does not start a new
        //    generation.
        const repeat = drive([
            configTag(0, avcC(SPS.bt709Limited)),
            frameTag(40, true),
            frameTag(80, false),
            configTag(120, avcC(SPS.bt709Limited)),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(repeat.init.length === 1, 'identical repeated configuration must not re-init');

        const fresh = drive([
            configTag(0, avcC(SPS.bt709Limited)),
            frameTag(40, true),
            frameTag(80, false),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(repeat.init[0].equals(fresh.init[0]),
            'repeated configuration must keep the same init segment');

        // 5. Video signal without colour description: write 2/2/2 unspecified
        //    plus an explicit range.
        const noColour = drive([
            configTag(0, avcC(SPS.signalNoColourFull)),
            frameTag(40, true),
            frameTag(80, false)
        ]);
        const noColourColr = readColr(noColour.init[0]);
        check(noColourColr.length === 1, 'signal without colour description still emits colr');
        check(noColourColr[0].colourPrimaries === 2 &&
            noColourColr[0].transferCharacteristics === 2 &&
            noColourColr[0].matrixCoefficients === 2,
            'missing colour description becomes three unspecified values');
        check(noColourColr[0].fullRangeFlag === 1, 'range is still taken from the SPS');

        const noColourLimited = drive([
            configTag(0, avcC(SPS.signalNoColourLimited)),
            frameTag(40, true),
            frameTag(80, false)
        ]);
        check(readColr(noColourLimited.init[0])[0].fullRangeFlag === 0,
            'limited range is preserved when colour description is missing');

        // 6. A colour change in the other direction (full -> limited) also
        //    produces a fresh init, and the old init keeps its own range.
        const reverse = drive([
            configTag(0, avcC(SPS.bt709Full)),
            frameTag(40, true),
            frameTag(80, false),
            configTag(120, avcC(SPS.bt709Limited)),
            frameTag(160, true),
            frameTag(200, false)
        ]);
        check(reverse.init.length === 2, 'reversing the range must emit a new init');
        check(readColr(reverse.init[0])[0].fullRangeFlag === 1, 'old init keeps full range');
        check(readColr(reverse.init[1])[0].fullRangeFlag === 0, 'new init gets limited range');
        assertVideoSampleIntegrity(check, reverse);
    }
};
