/*
 * Regression registration for task_support/README.md.
 *
 * Drives the real FLV demuxer -> MP4 remuxer pipeline with fixed SPS/FLV tags
 * and verifies that AVC SPS video-signal colour descriptions travel together
 * with the avcC into the fMP4 init segment as an avc1/colr (nclx) box, that
 * avcC-wide conflicts are rejected without disturbing the active generation,
 * that a real configuration change drains the old stashed last frame before
 * the new init, that identical configurations are not re-generated, and that
 * legacy inputs without a video signal get no colr.
 *
 * Run with: bash task_support/run.sh target
 * (each cases group runs in its own Node process via task_support/driver.mjs)
 */

// src/remux/mp4-remuxer.js -> utils/browser.js reads self.navigator at import
// time; task_support/baseline.mjs uses the same Node shim.
globalThis.self = globalThis;

const [{default: FLVDemuxer}, {default: MP4Remuxer}, {default: SPSParser},
    {resolveColorConfiguration}] = await Promise.all([
    import('../src/demux/flv-demuxer.js'),
    import('../src/remux/mp4-remuxer.js'),
    import('../src/demux/sps-parser.js'),
    import('../src/demux/color-config.js')
]);

// ---------------------------------------------------------------------------
// Fixed SPS NAL constants (Baseline, 16x16, 25 fps -> 40 ms sample duration).
// Each is a complete SPS NAL as stored inside an AVCDecoderConfigurationRecord
// (NAL header 0x67 included, no start code), produced by a deterministic bit
// writer and verified by SPSParser.
// ---------------------------------------------------------------------------

// BT.709 primaries / transfer / matrix, limited range.
const SPS_709_LIMITED = Uint8Array.from([
    0x67, 0x42, 0xc0, 0x1e, 0xf4, 0xf4, 0xd4, 0x04, 0x04, 0x05,
    0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0xc0
]);

// Another colour set: BT.2020 primaries (9), PQ transfer (16), BT.2020
// matrix (9), explicit full range.
const SPS_2020_FULL = Uint8Array.from([
    0x67, 0x42, 0xc0, 0x1e, 0xf4, 0xf4, 0xdc, 0x24, 0x40, 0x25,
    0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0xc0
]);

// Video signal declared (full range) but colour_description_present = 0:
// the three colour fields must compare / serialize as unspecified (2).
const SPS_NO_COLOUR_DESC_FULL = Uint8Array.from([
    0x67, 0x42, 0xc0, 0x1e, 0xf4, 0xf4, 0xd9, 0x00, 0x00, 0x03,
    0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0xc0
]);

// Same missing colour description, limited range.
const SPS_NO_COLOUR_DESC_LIMITED = Uint8Array.from([
    0x67, 0x42, 0xc0, 0x1e, 0xf4, 0xf4, 0xd1, 0x00, 0x00, 0x03,
    0x00, 0x01, 0x00, 0x00, 0x03, 0x00, 0x32, 0xc0
]);

// VUI present (timing only) but video_signal_type_present_flag = 0:
// legacy input, colour must not be guessed and no colr may be written.
const SPS_NO_VIDEO_SIGNAL = Uint8Array.from([
    0x67, 0x42, 0xc0, 0x1e, 0xf4, 0xf4, 0x20, 0x00, 0x00, 0x03,
    0x00, 0x20, 0x00, 0x00, 0x06, 0x58
]);

const PPS_DUMMY = Uint8Array.from([0x68, 0xce, 0x38, 0x80]);

// Fixed AVC sample NAL units: 4-byte length prefix + NAL payload.
const NAL_IDR = Uint8Array.from([0x00, 0x00, 0x00, 0x02, 0x65, 0x80]);  // IDR slice (type 5)
const NAL_P = Uint8Array.from([0x00, 0x00, 0x00, 0x02, 0x41, 0x80]);    // non-IDR slice (type 1)

const FLV_HEADER = Uint8Array.from([
    0x46, 0x4c, 0x56, 0x01, 0x01,  // 'FLV', version 1, flags: video only
    0x00, 0x00, 0x00, 0x09          // DataOffset = 9
]);
const PREV_TAG_SIZE0 = new Uint8Array(4);  // always 0

// ---------------------------------------------------------------------------
// Tiny ISO BMFF box reader (Node standard library only).
// ---------------------------------------------------------------------------

function walkBoxes(buf, start, end, callback) {
    let offset = start;
    while (offset + 8 <= end) {
        let size = buf.readUInt32BE(offset);
        let headerSize = 8;
        if (size === 1) {
            size = Number(buf.readBigUInt64BE(offset + 8));
            headerSize = 16;
        } else if (size === 0) {
            size = end - offset;
        }
        if (size < headerSize || offset + size > end) {
            break;
        }
        const type = buf.toString('latin1', offset + 4, offset + 8);
        callback(type, {
            type,
            offset,
            size,
            headerSize,
            bodyStart: offset + headerSize,
            bodyEnd: offset + size
        });
        offset += size;
    }
}

function findBox(buf, type, parent) {
    const start = parent ? parent.bodyStart : 0;
    const end = parent ? parent.bodyEnd : buf.length;
    let found = null;
    walkBoxes(buf, start, end, (boxType, box) => {
        if (boxType === type && found === null) {
            found = box;
        }
    });
    return found;
}

// A VideoSampleEntry (avc1) starts with the fixed SampleEntry (8 bytes:
// 6 reserved + data_reference_index) plus the 70-byte VisualSampleEntry
// fields; extension boxes such as avcC and colr follow that 78-byte prefix.
const VISUAL_SAMPLE_ENTRY_FIXED_SIZE = 78;

function findAvc1Child(buf, avc1, type) {
    let found = null;
    walkBoxes(buf, avc1.bodyStart + VISUAL_SAMPLE_ENTRY_FIXED_SIZE, avc1.bodyEnd,
        (boxType, box) => {
            if (boxType === type && found === null) {
                found = box;
            }
        });
    return found;
}

function parseInitSegment(data) {
    const buf = Buffer.from(data);
    const moov = findBox(buf, 'moov');
    const trak = moov ? findBox(buf, 'trak', moov) : null;
    const mdia = trak ? findBox(buf, 'mdia', trak) : null;
    const minf = mdia ? findBox(buf, 'minf', mdia) : null;
    const stbl = minf ? findBox(buf, 'stbl', minf) : null;
    const stsd = stbl ? findBox(buf, 'stsd', stbl) : null;
    // stsd body: version+flags (4) + entry_count (4), then the avc1 entry.
    const avc1 = stsd ? findBox(buf, 'avc1', {bodyStart: stsd.bodyStart + 8, bodyEnd: stsd.bodyEnd}) : null;
    const avcC = avc1 ? findAvc1Child(buf, avc1, 'avcC') : null;
    const colr = avc1 ? findAvc1Child(buf, avc1, 'colr') : null;

    let nclx = null;
    if (colr) {
        const p = colr.bodyStart;
        nclx = {
            colourType: buf.toString('latin1', p, p + 4),
            primaries: buf.readUInt16BE(p + 4),
            transfer: buf.readUInt16BE(p + 6),
            matrix: buf.readUInt16BE(p + 8),
            rangeByte: buf[p + 10],
            fullRange: (buf[p + 10] & 0x80) !== 0
        };
    }

    return {buf, moov, avc1, avcC, colr, nclx};
}

function parseMediaSegment(data) {
    const buf = Buffer.from(data);
    const moof = findBox(buf, 'moof');
    const mdat = findBox(buf, 'mdat');
    return {
        buf,
        moof,
        mdat,
        payload: mdat ? buf.subarray(mdat.bodyStart, mdat.bodyEnd) : Buffer.alloc(0)
    };
}

function nclxLabel(nclx) {
    if (!nclx) {
        return 'none';
    }
    return `${nclx.primaries}.${nclx.transfer}.${nclx.matrix}.${nclx.fullRange ? 1 : 0}`;
}

// ---------------------------------------------------------------------------
// FLV / avcC builders with fixed tags.
// ---------------------------------------------------------------------------

function concatBytes(parts) {
    const length = parts.reduce((sum, part) => sum + part.byteLength, 0);
    const out = new Uint8Array(length);
    let offset = 0;
    for (const part of parts) {
        out.set(part, offset);
        offset += part.byteLength;
    }
    return out;
}

function buildAvcc(spsList) {
    const parts = [
        new Uint8Array([
            1,                 // configurationVersion
            66,                // AVCProfileIndication (Baseline)
            0xc0,              // profile_compatibility
            30,                // AVCLevelIndication (3.0)
            0xff,              // lengthSizeMinusOne = 3 -> 4-byte NAL lengths
            0xe0 | (spsList.length & 0x1f)  // numOfSequenceParameterSets
        ])
    ];
    for (const sps of spsList) {
        parts.push(new Uint8Array([(sps.length >>> 8) & 0xff, sps.length & 0xff]));
        parts.push(sps);
    }
    parts.push(new Uint8Array([1]));  // numOfPictureParameterSets
    parts.push(new Uint8Array([(PPS_DUMMY.length >>> 8) & 0xff, PPS_DUMMY.length & 0xff]));
    parts.push(PPS_DUMMY);
    return concatBytes(parts);
}

function flvTag(tagType, timestamp, body) {
    const tag = new Uint8Array(11 + body.length + 4);
    const view = new DataView(tag.buffer);
    tag[0] = tagType;
    tag[1] = (body.length >>> 16) & 0xff;  // data size (3 bytes, big endian)
    tag[2] = (body.length >>> 8) & 0xff;
    tag[3] = body.length & 0xff;
    tag[4] = (timestamp >>> 16) & 0xff;    // timestamp upper byte
    tag[5] = (timestamp >>> 8) & 0xff;
    tag[6] = timestamp & 0xff;            // timestamp lower bytes
    tag[7] = (timestamp >>> 24) & 0xff;   // timestamp extended
    // tag[8..10] = StreamID (always 0)
    tag.set(body, 11);
    view.setUint32(11 + body.length, 11 + body.length, false);  // PreviousTagSize
    return tag;
}

function videoSeqHeaderTag(avcc) {
    const body = new Uint8Array(5 + avcc.length);
    body[0] = 0x17;  // FrameType = keyframe (1), CodecId = AVC (7)
    body[1] = 0x00;  // AVCPacketType = AVCDecoderConfigurationRecord
    // body[2..4] = CompositionTime = 0
    body.set(avcc, 5);
    return flvTag(9, 0, body);
}

function videoFrameTag(timestamp, keyframe, nalu, compositionTime = 0) {
    const body = new Uint8Array(5 + nalu.length);
    body[0] = (keyframe ? 0x10 : 0x20) | 0x07;  // FrameType + AVC
    body[1] = 0x01;                               // AVCPacketType = NALU
    body[2] = (compositionTime >>> 16) & 0xff;
    body[3] = (compositionTime >>> 8) & 0xff;
    body[4] = compositionTime & 0xff;
    body.set(nalu, 5);
    return flvTag(9, timestamp, body);
}

function headerChunk(avcc) {
    return concatBytes([FLV_HEADER, PREV_TAG_SIZE0, videoSeqHeaderTag(avcc)]);
}

function frameChunk(specs) {
    return concatBytes(specs.map(([timestamp, keyframe, nalu]) =>
        videoFrameTag(timestamp, keyframe, nalu)));
}

// ---------------------------------------------------------------------------
// Real demuxer + remuxer wiring, with ordered event recording.
// ---------------------------------------------------------------------------

function createPipeline() {
    const demuxer = new FLVDemuxer({dataOffset: 9, hasAudioTrack: false, hasVideoTrack: true}, {});
    const remuxer = new MP4Remuxer({isLive: false});
    const producer = {};
    remuxer.bindDataSource(producer);

    const inits = [];
    const media = [];
    const events = [];

    demuxer.onError = (code, info) => {
        throw new Error(`FLV demuxer error: ${code} ${info}`);
    };
    demuxer.onMediaInfo = () => {};
    demuxer.onMetaDataArrived = () => {};
    demuxer.onScriptDataArrived = () => {};
    demuxer.onTrackMetadata = producer.onTrackMetadata;
    demuxer.onDataAvailable = producer.onDataAvailable;

    remuxer.onInitSegment = (type, segment) => {
        inits.push(segment);
        events.push({kind: 'init', type: type, segment: segment});
    };
    remuxer.onMediaSegment = (type, segment) => {
        media.push(segment);
        events.push({kind: 'media', type: type, segment: segment});
    };

    let filePos = 0;
    const feed = (chunk) => {
        const start = filePos;
        // parseChunks expects an ArrayBuffer; copy the standalone builder bytes
        // so the backing buffer is exactly this chunk.
        const buffer = chunk.buffer.slice(chunk.byteOffset, chunk.byteOffset + chunk.byteLength);
        demuxer.parseChunks(buffer, filePos);
        filePos += chunk.byteLength;
        return start;
    };

    return {demuxer, remuxer, inits, media, events, feed, get filePos() {
        return filePos;
    }};
}

function checkBytes(check, actual, expected, message) {
    const a = Buffer.from(actual);
    const e = Buffer.from(expected);
    check(a.equals(e), `${message} (actual=${a.toString('hex')} expected=${e.toString('hex')})`);
}

// ---------------------------------------------------------------------------
// Group: legacy — old input that never declares video signal.
// ---------------------------------------------------------------------------

async function legacy(check) {
    const avcc = buildAvcc([SPS_NO_VIDEO_SIGNAL]);
    const pipeline = createPipeline();

    pipeline.feed(headerChunk(avcc));
    check(pipeline.inits.length === 1, 'legacy: exactly one init segment for the old input');

    const init = parseInitSegment(pipeline.inits[0].data);
    check(init.avc1 != null, 'legacy: avc1 sample entry exists');
    check(init.avcC != null, 'legacy: avcC box exists inside avc1');
    check(init.colr == null, 'legacy: no colr box when SPS does not declare video signal');
    check(init.nclx == null, 'legacy: no nclx colour description emitted');
    checkBytes(check, init.avcC.bodyStart ? init.buf.subarray(init.avcC.bodyStart, init.avcC.bodyEnd) : [],
        avcc, 'legacy: avcC payload is the original AVCDecoderConfigurationRecord');

    // Direct parser/aggregation agreement for the undeclared path.
    const parsed = SPSParser.parseSPS(SPS_NO_VIDEO_SIGNAL);
    check(parsed.color.videoSignalPresent === false, 'legacy: SPS parser reports no video signal');
    check(resolveColorConfiguration([parsed.color]) === null,
        'legacy: all-undeclared avcC resolves to no colour configuration');

    const framesStart = pipeline.feed(frameChunk([
        [0, true, NAL_IDR],
        [40, false, NAL_P]
    ]));
    check(pipeline.media.length === 1, 'legacy: batched two frames emit one fragment (last stashed)');
    check(pipeline.remuxer._videoStashedLastSample != null &&
        pipeline.remuxer._videoStashedLastSample.dts === 40,
        'legacy: the final frame remains stashed pending the next batch/flush');

    pipeline.remuxer.flushStashedSamples();
    check(pipeline.media.length === 2, 'legacy: flush releases the stashed final frame');

    const beginDts = pipeline.media.map((segment) => segment.info.beginDts);
    check(JSON.stringify(beginDts) === JSON.stringify([0, 40]),
        `legacy: video decode timestamps preserved [0,40], got ${JSON.stringify(beginDts)}`);
    const beginPts = pipeline.media.map((segment) => segment.info.beginPts);
    check(JSON.stringify(beginPts) === JSON.stringify([0, 40]),
        `legacy: presentation timestamps preserved [0,40], got ${JSON.stringify(beginPts)}`);

    const first = parseMediaSegment(pipeline.media[0].data);
    const second = parseMediaSegment(pipeline.media[1].data);
    checkBytes(check, first.payload, NAL_IDR, 'legacy: IDR NAL data preserved in mdat');
    checkBytes(check, second.payload, NAL_P, 'legacy: trailing P NAL data preserved in mdat');

    const keySync = pipeline.media[0].info.syncPoints;
    check(keySync.length === 1, 'legacy: one keyframe sync point in the first fragment');
    check(keySync[0].originalDts === 0, 'legacy: keyframe original DTS is 0');
    check(keySync[0].fileposition === framesStart,
        `legacy: keyframe file position preserved (${keySync[0].fileposition} === ${framesStart})`);

    console.log('COLOR_TEST_LEGACY ok init=1 colr=none fragments=2 dts=0,40');
}

// ---------------------------------------------------------------------------
// Group: conversion — BT.709 limited -> other primaries + full range.
// ---------------------------------------------------------------------------

async function conversion(check) {
    const avccA = buildAvcc([SPS_709_LIMITED]);
    const avccB = buildAvcc([SPS_2020_FULL]);
    const pipeline = createPipeline();

    // --- Configuration A: BT.709 / 1 / 1 / 1, limited range ---------------
    pipeline.feed(headerChunk(avccA));
    check(pipeline.inits.length === 1, 'conversion: init A emitted');
    const initA = parseInitSegment(pipeline.inits[0].data);
    check(initA.colr != null && initA.colr.size === 19, 'conversion: colr box is the 19-byte nclx box');
    check(initA.nclx != null && initA.nclx.colourType === 'nclx', 'conversion: colr uses colour_type nclx');
    check(initA.nclx.primaries === 1, `conversion A: primaries=1 (BT.709), got ${initA.nclx && initA.nclx.primaries}`);
    check(initA.nclx.transfer === 1, `conversion A: transfer=1, got ${initA.nclx && initA.nclx.transfer}`);
    check(initA.nclx.matrix === 1, `conversion A: matrix=1, got ${initA.nclx && initA.nclx.matrix}`);
    check(initA.nclx.rangeByte === 0x00 && initA.nclx.fullRange === false,
        'conversion A: limited range encoded as colour_range bit 0');
    const expectedColrA = Buffer.from([
        0x00, 0x00, 0x00, 0x13, 0x63, 0x6f, 0x6c, 0x72,
        0x6e, 0x63, 0x6c, 0x78, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00
    ]);
    check(initA.buf.subarray(initA.colr.offset, initA.colr.offset + initA.colr.size).equals(expectedColrA),
        'conversion A: exact colr/nclx bytes (1/1/1/limited)');
    checkBytes(check, initA.buf.subarray(initA.avcC.bodyStart, initA.avcC.bodyEnd), avccA,
        'conversion A: same avcC bytes handed to the init segment');

    // --- Old configuration material: two frames in one batch --------------
    const framesAStart = pipeline.feed(frameChunk([
        [0, true, NAL_IDR],
        [40, false, NAL_P]
    ]));
    check(pipeline.media.length === 1, 'conversion: old batch emits only the first fragment');
    check(pipeline.media[0].info.beginDts === 0 && pipeline.media[0].info.beginPts === 0,
        'conversion: old keyframe fragment begins at dts/pts 0');
    const pending = pipeline.remuxer._videoStashedLastSample;
    check(pending != null && pending.dts === 40, 'conversion: old config last frame (dts=40) is still pending in the remuxer');
    check(pipeline.media.every((segment) => segment.info.beginDts !== 40),
        'conversion: pending old last frame has not been submitted yet');
    const oldKeySync = pipeline.media[0].info.syncPoints;
    check(oldKeySync.length === 1 && oldKeySync[0].isSyncPoint === true, 'conversion: old keyframe marked as sync point');
    check(oldKeySync[0].fileposition === framesAStart, 'conversion: old keyframe fileposition preserved');

    // --- New configuration arrives as a second AVCDecoderConfigurationRecord
    const seqBStart = pipeline.feed(videoSeqHeaderTag(avccB));
    check(seqBStart >= framesAStart, 'conversion: second sequence header fed after old frames');

    // The old stashed last frame must be released BEFORE the new init.
    check(pipeline.inits.length === 2, 'conversion: new init B emitted after the change');
    const eventOrder = pipeline.events.map((event) => event.kind === 'init'
        ? 'init:' + nclxLabel(parseInitSegment(event.segment.data).nclx)
        : 'media:' + event.segment.info.beginDts);
    const flushOldIndex = eventOrder.indexOf('media:40');
    const initBIndex = eventOrder.findIndex((label) => label === 'init:9.16.9.1');
    check(flushOldIndex !== -1 && initBIndex !== -1,
        `conversion: ordered events contain old tail flush and new init: ${JSON.stringify(eventOrder)}`);
    check(flushOldIndex < initBIndex,
        `conversion: old pending last frame (event #${flushOldIndex}) is emitted before new init (event #${initBIndex}): ${JSON.stringify(eventOrder)}`);
    check(eventOrder[0] === 'init:1.1.1.0' && eventOrder[1] === 'media:0' &&
        eventOrder[2] === 'media:40' && eventOrder[3] === 'init:9.16.9.1',
        `conversion: generation event order is initA, media0, media40(old tail), initB; got ${JSON.stringify(eventOrder)}`);

    // The flushed tail is still old-configuration NAL data with old timestamp.
    const oldTail = parseMediaSegment(pipeline.media[1].data);
    check(pipeline.media[1].info.beginDts === 40 && pipeline.media[1].info.beginPts === 40,
        'conversion: flushed old tail keeps dts/pts 40');
    checkBytes(check, oldTail.payload, NAL_P, 'conversion: flushed old tail NAL data unchanged');

    const initB = parseInitSegment(pipeline.inits[1].data);
    check(initB.nclx != null && initB.nclx.colourType === 'nclx', 'conversion B: nclx box present');
    check(initB.nclx.primaries === 9, `conversion B: primaries=9 (BT.2020), got ${initB.nclx.primaries}`);
    check(initB.nclx.transfer === 16, `conversion B: transfer=16 (PQ), got ${initB.nclx.transfer}`);
    check(initB.nclx.matrix === 9, `conversion B: matrix=9 (BT.2020), got ${initB.nclx.matrix}`);
    check(initB.nclx.rangeByte === 0x80 && initB.nclx.fullRange === true,
        'conversion B: full range encoded as colour_range bit 0x80');
    const expectedColrB = Buffer.from([
        0x00, 0x00, 0x00, 0x13, 0x63, 0x6f, 0x6c, 0x72,
        0x6e, 0x63, 0x6c, 0x78, 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x80
    ]);
    check(initB.buf.subarray(initB.colr.offset, initB.colr.offset + initB.colr.size).equals(expectedColrB),
        'conversion B: exact colr/nclx bytes (9/16/9/full)');
    checkBytes(check, initB.buf.subarray(initB.avcC.bodyStart, initB.avcC.bodyEnd), avccB,
        'conversion B: new avcC bytes preserved alongside new colr');

    // --- Material after the switch belongs to the new configuration --------
    const framesBStart = pipeline.feed(frameChunk([
        [80, true, NAL_IDR],
        [120, false, NAL_P]
    ]));
    check(pipeline.media.length === 3, 'conversion: new batch emits its first fragment');
    const newKey = pipeline.media[2];
    check(newKey.info.beginDts === 80 && newKey.info.beginPts === 80,
        'conversion: new-config keyframe timestamp continues at 80');
    check(newKey.info.syncPoints.length === 1 &&
        newKey.info.syncPoints[0].fileposition === framesBStart,
        'conversion: new-config keyframe position preserved');
    checkBytes(check, parseMediaSegment(newKey.data).payload, NAL_IDR,
        'conversion: new-config IDR NAL data preserved');

    pipeline.remuxer.flushStashedSamples();
    check(pipeline.media.length === 4, 'conversion: final flush emits the new trailing frame');
    const allDts = pipeline.media.map((segment) => segment.info.beginDts);
    check(JSON.stringify(allDts) === JSON.stringify([0, 40, 80, 120]),
        `conversion: continuous video timestamps across generations [0,40,80,120], got ${JSON.stringify(allDts)}`);
    checkBytes(check, parseMediaSegment(pipeline.media[3].data).payload, NAL_P,
        'conversion: final new-config P NAL data preserved');

    // --- Same input, both camera generations inside ONE FLV buffer ---------
    // Mirrors the colleague's recording: seq A + old frames, then seq B + new
    // frames, all parsed by a single parseChunks() call. The demuxer flushes
    // the already-parsed old frames when it meets the second sequence header,
    // and the remuxer drains its stashed tail before the new init.
    const single = createPipeline();
    const singleBuffer = concatBytes([
        FLV_HEADER,
        PREV_TAG_SIZE0,
        videoSeqHeaderTag(avccA),
        frameChunk([[0, true, NAL_IDR], [40, false, NAL_P]]),
        videoSeqHeaderTag(avccB),
        frameChunk([[80, true, NAL_IDR], [120, false, NAL_P]])
    ]);
    single.feed(singleBuffer);
    single.remuxer.flushStashedSamples();

    check(single.inits.length === 2, 'single-buffer: two init segments for the two generations');
    const singleLabels = single.events.map((event) => event.kind === 'init'
        ? 'init:' + nclxLabel(parseInitSegment(event.segment.data).nclx)
        : 'media:' + event.segment.info.beginDts);
    check(JSON.stringify(singleLabels) ===
        JSON.stringify(['init:1.1.1.0', 'media:0', 'media:40', 'init:9.16.9.1', 'media:80', 'media:120']),
        `single-buffer: full ordered generation sequence, got ${JSON.stringify(singleLabels)}`);
    check(parseInitSegment(single.inits[0].data).nclx.primaries === 1, 'single-buffer: first init is BT.709 limited');
    const singleInitB = parseInitSegment(single.inits[1].data);
    check(singleInitB.nclx.primaries === 9 && singleInitB.nclx.transfer === 16 &&
        singleInitB.nclx.matrix === 9 && singleInitB.nclx.fullRange === true,
        'single-buffer: second init is BT.2020 full range');
    check(JSON.stringify(single.media.map((segment) => segment.info.beginDts)) ===
        JSON.stringify([0, 40, 80, 120]), 'single-buffer: timestamps preserved across the in-stream switch');
    checkBytes(check, parseMediaSegment(single.media[1].data).payload, NAL_P,
        'single-buffer: old tail released under the old generation');
    checkBytes(check, parseMediaSegment(single.media[2].data).payload, NAL_IDR,
        'single-buffer: new generation keyframe NAL intact');

    console.log('COLOR_TEST_CONVERSION ok init=2 nclxA=1.1.1.0 nclxB=9.16.9.1 order=initA,media0,media40,initB,media80,media120');
}

// ---------------------------------------------------------------------------
// Group: boundaries — missing fields, avcC-wide conflicts, duplicates,
// multi-SPS unanimity and the pure aggregation rules.
// ---------------------------------------------------------------------------

async function boundaries(check) {
    // --- Pure aggregation rules -------------------------------------------
    check(resolveColorConfiguration([]) === null, 'boundary: no SPS descriptors -> no colour config');
    check(resolveColorConfiguration([
        {videoSignalPresent: false},
        {videoSignalPresent: false}
    ]) === null, 'boundary: all SPS undeclared -> null');

    const missingDescFull = resolveColorConfiguration([
        {videoSignalPresent: true, fullRange: true, primaries: null, transfer: null, matrix: null}
    ]);
    check(missingDescFull != null && missingDescFull.conflict !== true &&
        missingDescFull.primaries === 2 && missingDescFull.transfer === 2 &&
        missingDescFull.matrix === 2 && missingDescFull.fullRange === 1,
        `boundary: explicit signal without colour description compares as 2/2/2 + range, got ${JSON.stringify(missingDescFull)}`);

    check(resolveColorConfiguration([
        SPSParser.parseSPS(SPS_709_LIMITED).color,
        SPSParser.parseSPS(SPS_2020_FULL).color
    ]).conflict === true, 'boundary: disagreeing declared SPS tuples -> conflict');

    check(resolveColorConfiguration([
        SPSParser.parseSPS(SPS_709_LIMITED).color,
        SPSParser.parseSPS(SPS_NO_VIDEO_SIGNAL).color
    ]).conflict === true, 'boundary: mixed declared/undeclared SPS -> conflict');

    const unanimousTwo = resolveColorConfiguration([
        SPSParser.parseSPS(SPS_709_LIMITED).color,
        SPSParser.parseSPS(SPS_709_LIMITED).color
    ]);
    check(unanimousTwo != null && unanimousTwo.conflict !== true &&
        unanimousTwo.primaries === 1 && unanimousTwo.transfer === 1 &&
        unanimousTwo.matrix === 1 && unanimousTwo.fullRange === 0,
        'boundary: two identical declared SPSs are unanimously accepted');

    // --- Explicit signal, missing colour description -> nclx 2/2/2 ---------
    const missingAvcc = buildAvcc([SPS_NO_COLOUR_DESC_FULL]);
    const pMissing = createPipeline();
    pMissing.feed(headerChunk(missingAvcc));
    check(pMissing.inits.length === 1, 'boundary: missing-description config still produces one init');
    const initMissing = parseInitSegment(pMissing.inits[0].data);
    check(initMissing.nclx != null && initMissing.nclx.colourType === 'nclx',
        'boundary: missing description still writes nclx (signal was declared)');
    check(initMissing.nclx.primaries === 2 && initMissing.nclx.transfer === 2 &&
        initMissing.nclx.matrix === 2, 'boundary: nclx fields are unspecified (2,2,2)');
    check(initMissing.nclx.rangeByte === 0x80 && initMissing.nclx.fullRange === true,
        'boundary: explicit full range survives without colour description');

    // Limited-range missing-description variant through the same box builder.
    const MP4 = (await import('../src/remux/mp4-generator.js')).default;
    const limitedMeta = {
        type: 'video', codec: 'avc1.42c01e', timescale: 1000, duration: 0,
        codecWidth: 16, codecHeight: 16, presentWidth: 16, presentHeight: 16,
        avcc: buildAvcc([SPS_NO_COLOUR_DESC_LIMITED]),
        colorConfig: resolveColorConfiguration([
            SPSParser.parseSPS(SPS_NO_COLOUR_DESC_LIMITED).color
        ])
    };
    const limitedInit = parseInitSegment(MP4.generateInitSegment(limitedMeta));
    check(limitedInit.nclx.primaries === 2 && limitedInit.nclx.transfer === 2 &&
        limitedInit.nclx.matrix === 2 && limitedInit.nclx.rangeByte === 0x00 &&
        limitedInit.nclx.fullRange === false,
        'boundary: missing description + limited range -> nclx 2/2/2 range bit 0');

    // --- avcC with two disagreeing SPS after a good active config ----------
    const pConflict = createPipeline();
    pConflict.feed(headerChunk(buildAvcc([SPS_709_LIMITED])));
    pConflict.feed(frameChunk([[0, true, NAL_IDR], [40, false, NAL_P]]));
    check(pConflict.inits.length === 1 && pConflict.media.length === 1,
        'boundary-conflict: baseline config A active with one emitted fragment');
    check(pConflict.remuxer._videoStashedLastSample != null &&
        pConflict.remuxer._videoStashedLastSample.dts === 40,
        'boundary-conflict: old tail stashed before the conflicting candidate');

    pConflict.feed(videoSeqHeaderTag(buildAvcc([SPS_709_LIMITED, SPS_2020_FULL])));
    check(pConflict.inits.length === 1,
        'boundary-conflict: conflicting multi-SPS avcC emits no new init');
    check(pConflict.events.length === 2,
        `boundary-conflict: no flush/init events from rejected candidate (events=${pConflict.events.length})`);
    check(pConflict.remuxer._videoMeta &&
        pConflict.remuxer._videoMeta.colorConfig &&
        pConflict.remuxer._videoMeta.colorConfig.primaries === 1,
        'boundary-conflict: remuxer keeps the previous accepted configuration');
    check(pConflict.remuxer._videoStashedLastSample != null &&
        pConflict.remuxer._videoStashedLastSample.dts === 40,
        'boundary-conflict: old pending frame remains queued after rejection');

    // The stream stays playable: a later valid new config performs the switch
    // and drains the still-pending old tail before its init.
    pConflict.feed(videoSeqHeaderTag(buildAvcc([SPS_2020_FULL])));
    check(pConflict.inits.length === 2, 'boundary-conflict: a later valid config is accepted');
    const labelsAfterRecovery = pConflict.events.map((event) => event.kind === 'init'
        ? 'init:' + nclxLabel(parseInitSegment(event.segment.data).nclx)
        : 'media:' + event.segment.info.beginDts);
    check(labelsAfterRecovery.indexOf('media:40') < labelsAfterRecovery.indexOf('init:9.16.9.1'),
        `boundary-conflict: recovery switch still drains old tail first: ${JSON.stringify(labelsAfterRecovery)}`);
    check(parseInitSegment(pConflict.inits[1].data).nclx.primaries === 9,
        'boundary-conflict: recovered init carries the new colour set');

    // --- Mixed declared/undeclared as the very first candidate -------------
    const pMixed = createPipeline();
    pMixed.feed(headerChunk(buildAvcc([SPS_709_LIMITED, SPS_NO_VIDEO_SIGNAL])));
    check(pMixed.inits.length === 0, 'boundary-mixed: mixed declaration candidate is rejected with no init');
    check(pMixed.remuxer._videoMeta === null, 'boundary-mixed: no active video metadata after rejection');
    // Later chunks are bare tags (no FLV header / PreviousTagSize0 prefix).
    pMixed.feed(videoSeqHeaderTag(buildAvcc([SPS_709_LIMITED])));
    check(pMixed.inits.length === 1, 'boundary-mixed: a subsequent consistent config is accepted');
    check(parseInitSegment(pMixed.inits[0].data).nclx.primaries === 1,
        'boundary-mixed: recovery init carries BT.709 nclx');

    // --- Exact duplicate configuration is not re-generated ------------------
    const pDup = createPipeline();
    const avccA = buildAvcc([SPS_709_LIMITED]);
    pDup.feed(headerChunk(avccA));
    pDup.feed(videoSeqHeaderTag(avccA));  // identical avcC / colour again
    pDup.feed(videoSeqHeaderTag(avccA));  // and again
    check(pDup.inits.length === 1, `boundary-dup: identical config re-delivered keeps one init (got ${pDup.inits.length})`);
    check(pDup.events.filter((e) => e.kind === 'init').length === 1,
        'boundary-dup: only one init event for repeated identical configuration');

    pDup.feed(frameChunk([[0, true, NAL_IDR], [40, false, NAL_P]]));
    pDup.remuxer.flushStashedSamples();
    check(pDup.media.length === 2, 'boundary-dup: playback continues normally after duplicate seq headers');
    check(JSON.stringify(pDup.media.map((s) => s.info.beginDts)) === JSON.stringify([0, 40]),
        'boundary-dup: timestamps unchanged');

    // --- Two identical non-empty SPS in one avcC is accepted ---------------
    const pMulti = createPipeline();
    pMulti.feed(headerChunk(buildAvcc([SPS_709_LIMITED, SPS_709_LIMITED])));
    check(pMulti.inits.length === 1, 'boundary-multi: avcC with two agreeing non-empty SPS accepted');
    const multiInit = parseInitSegment(pMulti.inits[0].data);
    check(multiInit.nclx != null && multiInit.nclx.primaries === 1 &&
        multiInit.nclx.transfer === 1 && multiInit.nclx.matrix === 1 &&
        multiInit.nclx.fullRange === false,
        'boundary-multi: nclx reflects the unanimous SPS colour tuple');
    checkBytes(check, multiInit.buf.subarray(multiInit.avcC.bodyStart, multiInit.avcC.bodyEnd),
        buildAvcc([SPS_709_LIMITED, SPS_709_LIMITED]),
        'boundary-multi: the full multi-SPS avcC is preserved');

    console.log('COLOR_TEST_BOUNDARIES ok aggregation=rules conflict=reject duplicate=no-regen multi-sps=accepted');
}

export const cases = {legacy, conversion, boundaries};
