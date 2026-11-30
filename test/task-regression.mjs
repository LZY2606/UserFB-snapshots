import test from 'node:test';
import assert from 'node:assert/strict';

// The browser-oriented import chain (IOController/loaders) touches self/window
// at module evaluation time; provide minimal globals before importing it.
globalThis.self = globalThis;
globalThis.window = globalThis;

const {planVerifiedSeek} = await import('../src/core/verified-seek.js');
const {default: TransmuxingController} = await import('../src/core/transmuxing-controller.js');
const {default: MediaInfo} = await import('../src/core/media-info.js');
const {default: FLVDemuxer} = await import('../src/demux/flv-demuxer.js');
const {createDefaultConfig} = await import('../src/config.js');

const tick = () => new Promise((resolve) => setTimeout(resolve, 0));

function spy() {
    const fn = (...args) => { fn.calls.push(args); };
    fn.calls = [];
    return fn;
}

function putU24(array, offset, value) {
    array[offset] = (value >>> 16) & 0xff;
    array[offset + 1] = (value >>> 8) & 0xff;
    array[offset + 2] = value & 0xff;
}

function putFlvTimestamp(array, offset, ts) {
    array[offset] = (ts >>> 16) & 0xff;
    array[offset + 1] = (ts >>> 8) & 0xff;
    array[offset + 2] = ts & 0xff;
    array[offset + 3] = (ts >>> 24) & 0xff;
}

function putFlvHeader(buf) {
    // FLV header (video only, DataOffset 9) + PreviousTagSize0
    buf.set([0x46, 0x4c, 0x56, 0x01, 0x01, 0x00, 0x00, 0x00, 0x09,
             0x00, 0x00, 0x00, 0x00]);
}

// Write one FLV video tag at absolute offset `at`, return the offset just past it.
function putVideoTag(buf, at, {timestamp, frameType = 0x17, packetType = 1, nals = []}) {
    const view = new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
    let body;
    if (packetType === 0) {
        // AVCDecoderConfigurationRecord (content irrelevant to verification)
        body = [frameType, 0x00, 0x00, 0x00, 0x00, 0x01];
    } else {
        body = [frameType, 0x01, 0x00, 0x00, 0x00];
        for (const nal of nals) {
            body.push((nal.length >>> 24) & 0xff, (nal.length >>> 16) & 0xff,
                      (nal.length >>> 8) & 0xff, nal.length & 0xff);
            body.push(...nal);
        }
    }
    const dataSize = body.length;
    buf[at] = 0x09;                 // VideoTag
    putU24(buf, at + 1, dataSize);
    putFlvTimestamp(buf, at + 4, timestamp);
    putU24(buf, at + 8, 0);        // StreamID, always 0
    buf.set(body, at + 11);
    view.setUint32(at + 11 + dataSize, 11 + dataSize);  // PreviousTagSize
    return at + 11 + dataSize + 4;
}

const IDR = [0x65];               // nal_ref_idc=3, type 5
const NON_IDR = [0x41];           // nal_ref_idc=2, type 1

// ---- Segment 0: AVC config entry + a real IDR whose table pointer is 4 bytes early
const seg0 = new Uint8Array(80);
putFlvHeader(seg0);
putVideoTag(seg0, 13, {timestamp: 0, packetType: 0});                 // AVC sequence header
putVideoTag(seg0, 34, {timestamp: 100, nals: [IDR]});                 // real IDR
// Raw AMF table (program ms), including the AVC config entry as index 0.
// Entry 1 points at offset 30, i.e. the PreviousTagSize 4 bytes before tag 34.
const table0 = {times: [0, 100], filepositions: [13, 30]};

// ---- Segment 1 (timestampBase 1000): config, a fake keyframe (non-IDR NALU),
//      then genuine IDRs
const seg1 = new Uint8Array(160);
putFlvHeader(seg1);
putVideoTag(seg1, 13, {timestamp: 0, packetType: 0});                 // AVC sequence header
putVideoTag(seg1, 34, {timestamp: 200, frameType: 0x17, nals: [NON_IDR]}); // claims keyframe
putVideoTag(seg1, 70, {timestamp: 300, nals: [IDR]});                 // real IDR A
putVideoTag(seg1, 100, {timestamp: 400, nals: [IDR]});                // real IDR B
const table1 = {
    times: [1000, 1200, 1300, 1400],
    filepositions: [13, 34, 70, 100]
};
const buffers = [seg0, seg1];
const sizes = [seg0.length, seg1.length];

function boundReader(segIndex, offset, size) {
    assert.ok(size <= 16, 'single read must not exceed 16 bytes');
    assert.ok(offset >= 0 && offset + size <= sizes[segIndex], 'read inside file bounds');
    return Promise.resolve(buffers[segIndex].slice(offset, offset + size));
}

test('Verified FLV seek', async () => {
    // ---------- planVerifiedSeek: pure verification rules ----------

    // Misaligned by 4 bytes: listed position 30 fails, alias 34 is the real tag
    assert.deepEqual(
        await planVerifiedSeek(table0, 100, seg0.length, (o, n) => boundReader(0, o, n), 0),
        {index: 1, milliseconds: 100, fileposition: 34}
    );

    // The first AMF entry is the AVC sequence header: never a seek target on its own
    assert.equal(
        await planVerifiedSeek(table0, 0, seg0.length, (o, n) => boundReader(0, o, n), 0),
        null
    );

    // Fake keyframe: frameType says keyframe but no IDR NALU -> candidate rejected,
    // and nothing earlier is a real IDR either, so the seek is refused
    assert.equal(
        await planVerifiedSeek(table1, 1200, seg1.length, (o, n) => boundReader(1, o, n), 1000),
        null
    );

    // Skipping the fake entry lands on the genuine IDR at 70
    assert.deepEqual(
        await planVerifiedSeek(table1, 1300, seg1.length, (o, n) => boundReader(1, o, n), 1000),
        {index: 2, milliseconds: 1300, fileposition: 70}
    );

    // Stale timestamp: table says 1298 but the tag DTS is 1300 (drift > 1ms) -> reject
    const staleTable = {
        times: [1000, 1200, 1298, 1400],
        filepositions: [13, 34, 70, 100]
    };
    assert.equal(
        await planVerifiedSeek(staleTable, 1300, seg1.length, (o, n) => boundReader(1, o, n), 1000),
        null
    );

    // Exactly 1ms drift is tolerated
    const driftTable = {
        times: [1000, 1200, 1301, 1400],
        filepositions: [13, 34, 70, 100]
    };
    assert.deepEqual(
        await planVerifiedSeek(driftTable, 1301, seg1.length, (o, n) => boundReader(1, o, n), 1000),
        {index: 2, milliseconds: 1301, fileposition: 70}
    );

    // Corrupted PreviousTagSize footer -> reject
    const badFooter = seg0.slice();
    new DataView(badFooter.buffer).setUint32(55, 18);  // real footer value must be 21
    assert.equal(
        await planVerifiedSeek(table0, 100, seg0.length,
            (o, n) => Promise.resolve(badFooter.slice(o, o + n)), 0),
        null
    );

    // Non-video tag at the candidate offset -> reject
    const audioTag = seg0.slice();
    audioTag[34] = 0x08;
    assert.equal(
        await planVerifiedSeek(table0, 100, seg0.length,
            (o, n) => Promise.resolve(audioTag.slice(o, o + n)), 0),
        null
    );

    // Short reads and reader failures never produce a jump
    assert.equal(
        await planVerifiedSeek(table1, 1300, seg1.length,
            async () => new Uint8Array(3), 1000),
        null
    );
    assert.equal(
        await planVerifiedSeek(table1, 1300, seg1.length,
            async () => { throw new Error('range request failed'); }, 1000),
        null
    );

    // NALU inspection is capped at 32: an IDR hidden behind 32 other NALUs is not trusted
    const longBuf = new Uint8Array(400);
    putFlvHeader(longBuf);
    const manyNals = [];
    for (let i = 0; i < 32; i++) {
        manyNals.push(NON_IDR);
    }
    manyNals.push(IDR);  // 33rd NALU, beyond the cap
    const longEnd = putVideoTag(longBuf, 13, {timestamp: 500, nals: manyNals});
    const longTable = {times: [1500], filepositions: [13]};
    assert.equal(
        await planVerifiedSeek(longTable, 1500, longEnd,
            (o, n) => Promise.resolve(longBuf.slice(o, o + n)), 1000),
        null
    );
    // ... while an IDR within the first 32 NALUs of a well-formed tag is accepted
    const okBuf = new Uint8Array(200);
    putFlvHeader(okBuf);
    const fewNals = [NON_IDR, NON_IDR, IDR, NON_IDR];
    const okEnd = putVideoTag(okBuf, 13, {timestamp: 500, nals: fewNals});
    assert.deepEqual(
        await planVerifiedSeek({times: [1500], filepositions: [13]}, 1500, okEnd,
            (o, n) => Promise.resolve(okBuf.slice(o, o + n)), 1000),
        {index: 0, milliseconds: 1500, fileposition: 13}
    );

    // Equal timestamps: the entry later in the list is tried first
    {
        const buf = new Uint8Array(120);
        putFlvHeader(buf);
        putVideoTag(buf, 13, {timestamp: 500, nals: [IDR]});
        putVideoTag(buf, 60, {timestamp: 500, nals: [IDR]});
        const firstOffsets = [];
        const reader = (o, n) => {
            firstOffsets.push(o);
            return Promise.resolve(buf.slice(o, o + n));
        };
        const result = await planVerifiedSeek(
            {times: [1500, 1500], filepositions: [13, 60]}, 1500, buf.length, reader, 1000);
        assert.deepEqual(result, {index: 1, milliseconds: 1500, fileposition: 60});
        assert.equal(firstOffsets[0], 60, 'later same-time entry must be probed first');
    }

    // At most the 8 nearest candidates are inspected, even with more entries
    {
        let calls = 0;
        const times = [];
        const filepositions = [];
        for (let i = 0; i < 10; i++) {
            times.push(1000 + i);
            filepositions.push(100 + i * 4);  // none of these tags exist (zero fill)
        }
        const result = await planVerifiedSeek(
            {times, filepositions}, 2000, 1000,
            (o, n) => { calls++; return Promise.resolve(new Uint8Array(n)); }, 0);
        assert.equal(result, null);
        // 8 candidates x (listed position + the +4 alias), one header read each
        assert.equal(calls, 16);
    }

    // ---------- TransmuxingController integration ----------

    function makeController() {
        const mds = {
            url: 'vod',
            duration: 2000,
            segments: [
                {duration: 1000, filesize: sizes[0], url: 'seg0'},
                {duration: 1000, filesize: sizes[1], url: 'seg1'}
            ]
        };
        const ctl = new TransmuxingController(mds, createDefaultConfig());
        const mi = new MediaInfo();
        mi.hasKeyframesIndex = true;
        mi.segments = [];
        ctl._mediaInfo = mi;
        ctl._rawKeyframesIndex = {0: table0, 1: table1};
        ctl._remuxer = {seek: spy(), insertDiscontinuity: spy()};
        ctl._ioctl = {seek: spy(), destroy: spy(), totalLength: sizes[0]};
        ctl._demuxer = {resetMediaInfo: spy(), timestampBase: 0};
        ctl._loadSegment = spy((segIndex) => {
            // mimic the real controller: a fresh IOController owns the new segment
            ctl._currentSegmentIndex = segIndex;
            ctl._ioctl = {seek: spy(), destroy: spy(), totalLength: sizes[segIndex]};
        });
        ctl._reportSegmentMediaInfo = spy();
        ctl._enableStatisticsReporter = () => {};
        ctl._disableStatisticsReporter = () => {};
        return ctl;
    }

    // Intra-segment seek: corrected position 34 (not the hinted 30) reaches IO
    {
        const ctl = makeController();
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(100);
        await tick();
        assert.deepEqual(ctl._ioctl.seek.calls, [[34]]);
        assert.deepEqual(ctl._remuxer.seek.calls, [[100]]);
        assert.equal(ctl._pendingResolveSeekPoint, 100);
        assert.equal(ctl._loadSegment.calls.length, 0);
    }

    // Cross-segment seek past the fake keyframe: only the verified IDR loads
    {
        const ctl = makeController();
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(1300);
        await tick();
        assert.deepEqual(ctl._loadSegment.calls, [[1, 70]]);
        assert.deepEqual(ctl._remuxer.seek.calls, [[1300]]);
        assert.equal(ctl._remuxer.insertDiscontinuity.calls.length, 1);
        assert.equal(ctl._demuxer.resetMediaInfo.calls.length, 1);
        assert.equal(ctl._demuxer.timestampBase, 1000);
        assert.equal(ctl._pendingResolveSeekPoint, 1300);
    }

    // No legal position: nothing is moved, the playing picture is preserved
    {
        const ctl = makeController();
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(1200);  // only the fake non-IDR and the config tag are candidates
        await tick();
        assert.equal(ctl._loadSegment.calls.length, 0);
        assert.equal(ctl._remuxer.seek.calls.length, 0);
        assert.equal(ctl._ioctl.seek.calls.length, 0);
        assert.equal(ctl._pendingResolveSeekPoint, null);
    }

    // Reader failure: keep the current picture, no IO redirect
    {
        const ctl = makeController();
        ctl.setVerifiedSeekReader(async () => { throw new Error('network down'); });
        ctl.seek(1300);
        await tick();
        assert.equal(ctl._loadSegment.calls.length, 0);
        assert.equal(ctl._remuxer.seek.calls.length, 0);
        assert.equal(ctl._pendingResolveSeekPoint, null);
    }

    // Missing known length: hold the seek, then retry once the length is known
    {
        const ctl = makeController();
        ctl._mediaDataSource.segments[0].filesize = 0;
        ctl._ioctl.totalLength = null;
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(100);
        await tick();
        assert.equal(ctl._ioctl.seek.calls.length, 0);
        assert.equal(ctl._pendingVerifiedSeek, 100);
        assert.equal(ctl._pendingSeekTime, 100, 'incoming segments are held while deferred');
        ctl._ioctl.totalLength = sizes[0];
        ctl.seek(100);  // required data is now available
        await tick();
        assert.deepEqual(ctl._ioctl.seek.calls, [[34]]);
        assert.equal(ctl._pendingSeekTime, null, 'pipeline resumes after the seek resolves');
        assert.equal(ctl._pendingVerifiedSeek, null);
    }

    // Deferred verify that finds no legal position: the held pipeline resumes
    // (the current picture is preserved rather than frozen)
    {
        const ctl = makeController();
        ctl._mediaDataSource.segments[0].filesize = 0;
        ctl._ioctl.totalLength = null;
        ctl._rawKeyframesIndex[0] = {times: [100], filepositions: [70]};  // no real tag at 70
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(100);
        await tick();
        assert.equal(ctl._pendingSeekTime, 100);
        ctl._ioctl.totalLength = sizes[0];
        ctl.seek(100);  // verification runs, every candidate is rejected
        await tick();
        assert.equal(ctl._ioctl.seek.calls.length, 0);
        assert.equal(ctl._loadSegment.calls.length, 0);
        assert.equal(ctl._pendingSeekTime, null, 'media segments flow again after refusal');
        assert.equal(ctl._pendingVerifiedSeek, null);
    }

    // Missing keyframes table: hold until the segment metadata (and table) arrives
    {
        const ctl = makeController();
        ctl._rawKeyframesIndex = {};  // no table known yet for the current segment
        ctl.setVerifiedSeekReader((s, o, n) => boundReader(s, o, n));
        ctl.seek(100);
        await tick();
        assert.equal(ctl._ioctl.seek.calls.length, 0);
        assert.equal(ctl._pendingVerifiedSeek, 100);

        // Simulate the demuxer exposing the full AMF table and then mediaInfo
        ctl._rawKeyframesIndex[0] = table0;
        ctl._onMediaInfo({hasKeyframesIndex: true, keyframesIndex: {}});
        await tick();
        await tick();
        assert.deepEqual(ctl._ioctl.seek.calls, [[34]]);
        assert.equal(ctl._pendingVerifiedSeek, null);
    }

    // Out-of-order resolution: the earlier request's promise resolves after the
    // later one, but it must never seek the player back to the old segment
    {
        const ctl = makeController();
        let releaseEarly;
        const earlyGate = new Promise((resolve) => { releaseEarly = resolve; });
        ctl.setVerifiedSeekReader((segIndex, offset, size) => {
            assert.ok(size <= 16 && offset >= 0 && offset + size <= sizes[segIndex]);
            if (segIndex === 0) {
                return earlyGate.then(() => seg0.slice(offset, offset + size));
            }
            return Promise.resolve(seg1.slice(offset, offset + size));
        });

        const initialIoctl = ctl._ioctl;
        ctl.seek(100);    // earlier request, segment 0, kept pending
        ctl.seek(1300);   // later request, segment 1, resolves immediately
        await tick();

        // The later request has already been applied
        assert.deepEqual(ctl._loadSegment.calls, [[1, 70]]);
        assert.deepEqual(ctl._remuxer.seek.calls, [[1300]]);
        const appliedLoads = ctl._loadSegment.calls.length;

        releaseEarly();   // now the stale segment-0 verification completes
        await tick();
        await tick();

        assert.equal(ctl._loadSegment.calls.length, appliedLoads);
        assert.equal(initialIoctl.seek.calls.length, 0);  // no jump back into segment 0
        assert.deepEqual(ctl._remuxer.seek.calls, [[1300]]);
    }

    // stop() invalidates in-flight verification promises as well
    {
        const ctl = makeController();
        const initialIoctl = ctl._ioctl;
        let releaseStopped;
        const gate = new Promise((resolve) => { releaseStopped = resolve; });
        ctl.setVerifiedSeekReader((s, offset, size) =>
            gate.then(() => buffers[s].slice(offset, offset + size)));
        ctl.seek(100);
        ctl.stop();
        releaseStopped();
        await tick();
        await tick();
        assert.equal(initialIoctl.seek.calls.length, 0);
        assert.equal(ctl._loadSegment.calls.length, 0);
        assert.equal(ctl._pendingResolveSeekPoint, null);
    }

    // Without a verified reader the legacy path is untouched: it trusts the
    // table and jumps straight to the hinted (uncorrected) position
    {
        const ctl = makeController();
        const segInfo = new MediaInfo();
        segInfo.hasKeyframesIndex = true;
        segInfo.keyframesIndex = {times: [0, 100], filepositions: [13, 30]};
        ctl._mediaInfo.segments[0] = segInfo;
        ctl.seek(100);
        assert.deepEqual(ctl._ioctl.seek.calls, [[30]]);
        assert.equal(ctl._pendingResolveSeekPoint, 100);
    }

    // ---------- Demuxer: verified path receives the FULL AMF table ----------

    // AMF value string: carries the 0x02 type marker (used for "onMetaData")
    function amfString(value) {
        const bytes = new TextEncoder().encode(value);
        return [0x02, (bytes.length >>> 8) & 0xff, bytes.length & 0xff, ...bytes];
    }
    // AMF object/ECMA property name: raw length-prefixed string, NO type marker
    function amfKey(value) {
        const bytes = new TextEncoder().encode(value);
        return [(bytes.length >>> 8) & 0xff, bytes.length & 0xff, ...bytes];
    }
    function amfDouble(value) {
        const buf = new ArrayBuffer(8);
        new DataView(buf).setFloat64(0, value, false);
        return [0x00, ...new Uint8Array(buf)];
    }
    function amfStrictArray(items) {
        const out = [0x0a, 0, 0, 0, items.length];
        for (const item of items) {
            out.push(...item);
        }
        return out;
    }
    function amfObject(entries) {
        const out = [0x03];
        for (const [key, value] of entries) {
            out.push(...amfKey(key), ...value);
        }
        out.push(0x00, 0x00, 0x09);
        return out;
    }

    const keyframesObject = amfObject([
        ['times', amfStrictArray([amfDouble(0), amfDouble(0.1)])],
        ['filepositions', amfStrictArray([amfDouble(17), amfDouble(40)])]
    ]);
    const ecmaArray = [0x08, 0x00, 0x00, 0x00, 0x01,
                       ...amfKey('keyframes'), ...keyframesObject, 0x00, 0x00, 0x09];
    const scriptBody = [...amfString('onMetaData'), ...ecmaArray];
    const chunk = new Uint8Array(13 + 11 + scriptBody.length + 4);
    putFlvHeader(chunk);
    chunk[13] = 0x12;  // ScriptData tag
    putU24(chunk, 14, scriptBody.length);
    putFlvTimestamp(chunk, 17, 0);
    putU24(chunk, 21, 0);
    chunk.set(scriptBody, 24);
    new DataView(chunk.buffer).setUint32(24 + scriptBody.length, 11 + scriptBody.length);

    const probe = FLVDemuxer.probe(chunk);
    assert.equal(probe.match, true);
    const demuxer = new FLVDemuxer(probe, {});
    let rawTable = null;
    demuxer.onError = () => {};
    demuxer.onMediaInfo = () => {};
    demuxer.onTrackMetadata = () => {};
    demuxer.onDataAvailable = () => {};
    demuxer.onRawKeyframesIndex = (table) => { rawTable = table; };
    demuxer.parseChunks(chunk.buffer, 0);

    assert.ok(rawTable, 'raw AMF keyframes table must be exposed');
    assert.equal(rawTable.times.length, 2, 'the AVC config entry (index 0) is retained');
    assert.deepEqual(rawTable.times, [0, 100]);
    assert.deepEqual(Array.from(rawTable.filepositions), [17, 40]);
});
