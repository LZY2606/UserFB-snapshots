import {test} from 'node:test';
import assert from 'node:assert/strict';

globalThis.self = globalThis;

const {planVerifiedSeek} = await import('../src/core/verified-seek.js');
const {default: TransmuxingController} = await import('../src/core/transmuxing-controller.js');
const {default: MediaInfo} = await import('../src/core/media-info.js');

// ---------------------------------------------------------------------------
// Tiny FLV segment builders
// ---------------------------------------------------------------------------

function writeUInt32BE(array, offset, value) {
    array[offset] = (value >>> 24) & 0xFF;
    array[offset + 1] = (value >>> 16) & 0xFF;
    array[offset + 2] = (value >>> 8) & 0xFF;
    array[offset + 3] = value & 0xFF;
}

// Writes one complete FLV video tag (header + body + PreviousTagSize) and
// returns the offset just past the tag.
function writeTag(data, at, options) {
    let timestamp = options.timestamp || 0;
    let frameType = options.frameType == undefined ? 1 : options.frameType;
    let nalu = options.nalu == undefined ? 0x65 : options.nalu;
    let packetType = options.packetType == undefined ? 1 : options.packetType;
    let previousSize = options.previousSize == undefined ? 21 : options.previousSize;

    let dataSize = 10;  // VideoData + AVCPacketType + CompositionTime + one NALU

    data[at] = 9;  // video tag
    data[at + 1] = (dataSize >>> 16) & 0xFF;
    data[at + 2] = (dataSize >>> 8) & 0xFF;
    data[at + 3] = dataSize & 0xFF;
    data[at + 4] = (timestamp >>> 16) & 0xFF;
    data[at + 5] = (timestamp >>> 8) & 0xFF;
    data[at + 6] = timestamp & 0xFF;
    data[at + 7] = (timestamp >>> 24) & 0xFF;
    // stream id (at + 8 .. + 10) stays zero
    data[at + 11] = (frameType << 4) | 7;  // frame type + AVC codec id
    data[at + 12] = packetType;            // AVCPacketType
    // composition time (at + 13 .. + 15) stays zero
    writeUInt32BE(data, at + 16, 1);       // NALU length
    data[at + 20] = nalu;                  // NALU header
    writeUInt32BE(data, at + 21, previousSize);

    return at + 25;
}

// Segment 0 (timestamp base 0): first entry real IDR, second entry stored as
// PreviousTagSize position (misaligned by 4), third is a fake keyframe
// (frameType=1 but NALU is not an IDR), fourth is a real IDR.
function buildSegment0() {
    let data = new Uint8Array(180);
    writeTag(data, 20, {timestamp: 0, nalu: 0x65});
    writeTag(data, 60, {timestamp: 500, nalu: 0x65});
    writeTag(data, 100, {timestamp: 1000, nalu: 0x41});   // frameType 1, non-IDR
    writeTag(data, 140, {timestamp: 1500, nalu: 0x65});
    return data;
}

// Segment 1 (timestamp base 2000): entry 0 is an AVC config packet (not a
// NALU), the rest are real IDR frames.
function buildSegment1() {
    let data = new Uint8Array(160);
    writeTag(data, 0, {timestamp: 0, packetType: 0, nalu: 0x65});
    writeTag(data, 30, {timestamp: 100, nalu: 0x65});
    writeTag(data, 70, {timestamp: 500, nalu: 0x65});
    return data;
}

const segment0 = buildSegment0();
const segment1 = buildSegment1();

const AMF0_SECONDS = {
    times: [0, 0.5, 1.0, 1.5],
    filepositions: [20, 56, 100, 140]   // 56 is 60 - 4
};
const AMF1_SECONDS = {
    times: [0, 0.1, 0.5],
    filepositions: [0, 30, 70]
};

function programTable(amfTable, timestampBase) {
    return {
        times: amfTable.times.map((time) => timestampBase + Math.floor(time * 1000)),
        filepositions: amfTable.filepositions.slice(0)
    };
}

function makeReader(buffers, delaysBySegment) {
    let delays = delaysBySegment || {};
    let readCounts = {};
    let reader = async (segmentIndex, offset, size) => {
        readCounts[segmentIndex] = (readCounts[segmentIndex] || 0) + 1;
        if (delays[segmentIndex] != null) {
            await delays[segmentIndex];
        }
        let buffer = buffers[segmentIndex];
        if (buffer == null) {
            throw new Error('no segment');
        }
        return buffer.slice(offset, offset + size);
    };
    reader.readCounts = readCounts;
    return reader;
}

// ---------------------------------------------------------------------------
// planVerifiedSeek unit checks
// ---------------------------------------------------------------------------

test('Verified FLV seek', async (t) => {
    // The first entry is verified too, rather than being skipped as an
    // AVC config placeholder.
    assert.deepEqual(
        await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 0, segment0.length,
            async (offset, size) => segment0.slice(offset, offset + size), 0),
        {index: 0, milliseconds: 0, fileposition: 20});

    // A real IDR at 1500 is the nearest candidate.
    assert.deepEqual(
        await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 1500, segment0.length,
            async (offset, size) => segment0.slice(offset, offset + size), 0),
        {index: 3, milliseconds: 1500, fileposition: 140});

    // At 1000 the candidate is a fake keyframe (frameType marks it as one but
    // the NALU is not an IDR). It must be rejected; the pointer stored 4 bytes
    // early must be recovered by trying fileposition + 4.
    assert.deepEqual(
        await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 1000, segment0.length,
            async (offset, size) => segment0.slice(offset, offset + size), 0),
        {index: 1, milliseconds: 500, fileposition: 60});

    // A legit IDR elsewhere in the file with the wrong DTS must not satisfy the
    // index entry's time.
    let staleTable = {times: [900], filepositions: [20]};
    assert.equal(
        await planVerifiedSeek(staleTable, 900, segment0.length,
            async (offset, size) => segment0.slice(offset, offset + size), 0),
        null);

    // Timestamp base participates in the DTS check: tags whose DTS was shifted
    // by a different segment base must not match.
    let baseTable = programTable(AMF1_SECONDS, 2000);
    assert.equal(
        await planVerifiedSeek(baseTable, 2100, segment1.length,
            async (offset, size) => segment1.slice(offset, offset + size), 0),
        null);
    assert.deepEqual(
        await planVerifiedSeek(baseTable, 2100, segment1.length,
            async (offset, size) => segment1.slice(offset, offset + size), 2000),
        {index: 1, milliseconds: 2100, fileposition: 30});

    // A first entry that is an AVC config packet is rejected by the same rules.
    assert.equal(
        await planVerifiedSeek(programTable(AMF1_SECONDS, 2000), 2000, segment1.length,
            async (offset, size) => segment1.slice(offset, offset + size), 2000),
        null);

    // Short reads and truncation fall through to null.
    assert.equal(
        await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 1500, segment0.length - 1,
            async (offset, size) => new Uint8Array(Math.max(0, size - 1)), 0),
        null);
    assert.equal(
        await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 1500, segment0.length,
            async (offset, size) => new Uint8Array(0), 0),
        null);

    // Never reads more than 16 bytes at a time.
    let maxRead = 0;
    await planVerifiedSeek(programTable(AMF0_SECONDS, 0), 1500, segment0.length,
        async (offset, size) => {
            maxRead = Math.max(maxRead, size);
            return segment0.slice(offset, offset + size);
        }, 0);
    assert.ok(maxRead > 0 && maxRead <= 16);

    // The trailing PreviousTagSize must match the tag byte length.
    let badFooter = buildSegment0();
    writeUInt32BE(badFooter, 20 + 21, 18);
    assert.equal(
        await planVerifiedSeek({times: [0], filepositions: [20]}, 0, badFooter.length,
            async (offset, size) => badFooter.slice(offset, offset + size), 0),
        null);

    // Only the 8 most recent candidates are considered.
    let wide = {
        times: [0, 10, 20, 30, 40, 50, 60, 70, 80, 90],
        filepositions: [20, 20, 20, 20, 20, 20, 20, 20, 20, 20]
    };
    let verifiedWide = await planVerifiedSeek(wide, 90, segment0.length,
        async (offset, size) => {
            // Only the tag at 20 (time 0) is real; the other positions are fake.
            if (offset === 20 || offset === 24) {
                return segment0.slice(offset, offset + size);
            }
            return new Uint8Array(size);
        }, 0);
    // Candidates are indices 9..2 (8 entries); none has time 0, so no match.
    assert.equal(verifiedWide, null);

    // -----------------------------------------------------------------------
    // TransmuxingController integration
    // -----------------------------------------------------------------------

    function makeController(options) {
        options = options || {};
        let segments = [
            {duration: 2000, filesize: options.sizes === false ? undefined : segment0.length, url: 'seg0'},
            {duration: 2000, filesize: options.sizes === false ? undefined : segment1.length, url: 'seg1'}
        ];
        let mds = {duration: 4000, url: 'seg0', segments: segments};
        let controller = new TransmuxingController(mds, {});

        let seekCalls = [];
        let remuxerSeeks = [];
        let loadCalls = [];
        controller._ioctl = {
            totalLength: options.ioctlLength == null ? null : options.ioctlLength,
            seek: (position) => seekCalls.push(position),
            destroy: () => {}
        };
        controller._remuxer = {
            seek: (time) => remuxerSeeks.push(time),
            insertDiscontinuity: () => {}
        };
        controller._demuxer = {
            timestampBase: 0,
            resetMediaInfo: () => {}
        };
        controller._internalAbort = () => {};
        controller._loadSegment = (segmentIndex, from) => {
            controller._currentSegmentIndex = segmentIndex;
            loadCalls.push({segmentIndex: segmentIndex, from: from});
        };

        // Feed each segment's original AMF table the same way demuxing does.
        function feedMediaInfo(segmentIndex) {
            let table = segmentIndex === 0 ? AMF0_SECONDS : AMF1_SECONDS;
            controller._demuxer.keyframesTable = {
                times: table.times.slice(0),
                filepositions: table.filepositions.slice(0)
            };
            let mi = new MediaInfo();
            mi.hasKeyframesIndex = true;
            mi.segments = null;
            controller._onMediaInfo(mi);
        }

        for (let i = 0; i < 2; i++) {
            controller._currentSegmentIndex = i;
            feedMediaInfo(i);
        }
        controller._currentSegmentIndex = 0;

        return {controller, seekCalls, remuxerSeeks, loadCalls, feedMediaInfo};
    }

    async function waitUntil(predicate) {
        let deadline = Date.now() + 2000;
        while (!predicate()) {
            if (Date.now() > deadline) {
                throw new Error('timeout waiting for condition');
            }
            await new Promise((resolve) => setTimeout(resolve, 2));
        }
    }

    await t.test('applies only the verified position after verification', async () => {
        let env = makeController();
        let reader = makeReader({0: segment0, 1: segment1});
        env.controller.setVerifiedSeekReader(reader);
        env.controller.seek(1000);

        // Nothing happens synchronously.
        assert.equal(env.seekCalls.length, 0);
        await waitUntil(() => env.seekCalls.length === 1);

        // The verified position is the real tag at 60, not the hinted 100.
        assert.deepEqual(env.seekCalls, [60]);
        assert.equal(env.controller._pendingResolveSeekPoint, 500);
        assert.deepEqual(env.remuxerSeeks, [500]);
        assert.ok(reader.readCounts[0] > 0);
        env.controller.stop();
    });

    await t.test('cross-segment seek also verifies before loading', async () => {
        let env = makeController();
        let reader = makeReader({0: segment0, 1: segment1});
        env.controller.setVerifiedSeekReader(reader);
        env.controller.seek(2100);

        assert.equal(env.loadCalls.length, 0);
        await waitUntil(() => env.loadCalls.length === 1);
        assert.deepEqual(env.loadCalls, [{segmentIndex: 1, from: 30}]);
        assert.equal(env.controller._currentSegmentIndex, 1);
        assert.equal(env.controller._pendingResolveSeekPoint, 2100);
        assert.deepEqual(env.remuxerSeeks, [2100]);
        env.controller.stop();
    });

    await t.test('no legal position leaves playback untouched', async () => {
        let env = makeController();
        let reader = makeReader({0: segment0, 1: segment1});
        env.controller.setVerifiedSeekReader(reader);
        // Point only at the fake keyframe at 100.
        env.controller._segmentKeyframes[0] = {times: [1000], filepositions: [100]};
        env.controller.seek(1000);

        await new Promise((resolve) => setTimeout(resolve, 30));
        assert.equal(env.seekCalls.length, 0);
        assert.deepEqual(env.remuxerSeeks, []);
        env.controller.stop();
    });

    await t.test('failed reads leave playback untouched', async () => {
        let env = makeController();
        env.controller.setVerifiedSeekReader(async () => {
            throw new Error('range read failed');
        });
        env.controller.seek(1000);

        await new Promise((resolve) => setTimeout(resolve, 30));
        assert.equal(env.seekCalls.length, 0);
        assert.deepEqual(env.remuxerSeeks, []);
        env.controller.stop();
    });

    await t.test('unknown length defers, then a later request verifies', async () => {
        let env = makeController({sizes: false});
        let reader = makeReader({0: segment0, 1: segment1});

        env.controller.setVerifiedSeekReader(reader);
        env.controller.seek(1000);
        await new Promise((resolve) => setTimeout(resolve, 20));

        // No length: keep playing, no seek.
        assert.equal(env.seekCalls.length, 0);

        env.controller._mediaDataSource.segments[0].filesize = segment0.length;
        env.controller.setVerifiedSeekReader(reader);  // required data now known
        await waitUntil(() => env.seekCalls.length === 1);
        assert.deepEqual(env.seekCalls, [60]);
        env.controller.stop();
    });

    await t.test('a stale earlier request cannot jump back', async () => {
        let env = makeController();
        let release;
        let gate = new Promise((resolve) => {
            release = resolve;
        });
        let gatedReads = 0;
        let reader = async (segmentIndex, offset, size) => {
            if (segmentIndex === 1) {
                gatedReads++;
                await gate;
            }
            let buffer = segmentIndex === 0 ? segment0 : segment1;
            return buffer.slice(offset, offset + size);
        };
        env.controller.setVerifiedSeekReader(reader);

        // Earlier request: cross-segment to segment 1, reads are blocked.
        env.controller.seek(2100);
        await waitUntil(() => gatedReads > 0);

        // Later request: intra-segment to segment 0, resolves immediately.
        env.controller.seek(500);
        await waitUntil(() => env.seekCalls.length === 1);
        assert.deepEqual(env.seekCalls, [60]);

        // Let the stale request finish; it must be discarded.
        release();
        await new Promise((resolve) => setTimeout(resolve, 30));
        assert.equal(env.loadCalls.length, 0);
        assert.equal(env.controller._currentSegmentIndex, 0);
        assert.equal(env.controller._pendingResolveSeekPoint, 500);
        env.controller.stop();
    });

    await t.test('stop invalidates an in-flight verification', async () => {
        let env = makeController();
        let release;
        let gate = new Promise((resolve) => {
            release = resolve;
        });
        let started = false;
        env.controller.setVerifiedSeekReader(async (segmentIndex, offset, size) => {
            started = true;
            await gate;
            return segment0.slice(offset, offset + size);
        });
        env.controller.seek(1000);
        await waitUntil(() => started);

        env.controller.stop();
        release();
        await new Promise((resolve) => setTimeout(resolve, 30));
        assert.equal(env.seekCalls.length, 0);
        assert.deepEqual(env.remuxerSeeks, []);
    });

    await t.test('old seek path is untouched without a reader', async () => {
        let env = makeController();
        // Populate a normal exported keyframes index on the segment.
        env.controller._mediaInfo.segments[0].keyframesIndex =
            programTable(AMF0_SECONDS, 0);
        env.controller.seek(1000);
        // getNearestKeyframe floors to index 2 (time 1000) at fileposition 100.
        assert.deepEqual(env.seekCalls, [100]);
        assert.equal(env.controller._pendingResolveSeekPoint, 1000);
        env.controller.stop();
    });
});
