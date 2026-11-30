const test = require('node:test');
const assert = require('node:assert/strict');

const { Muxer, ArrayBufferTarget, StreamTarget } = require('../.task-build/index.js');
const {
	samplesToNanoseconds,
	readOpusHeadPreSkip,
	validateAudioChunkTiming
} = require('../.task-build/opus-trim.js');

const SAMPLE_RATE = 48000;
const PRE_SKIP_SAMPLES = 312;
const DISCARD_SAMPLES = 188; // 188 samples = 3.916667 ms: deliberately not a whole number of milliseconds
const PACKET_SAMPLES = 960; // 20 ms of 48 kHz audio

const EBML_ID = {
	EBML: 0x1a45dfa3,
	Info: 0x1549a966,
	TimestampScale: 0x2ad7b1,
	Duration: 0x4489,
	Tracks: 0x1654ae6b,
	TrackEntry: 0xae,
	CodecPrivate: 0x63a2,
	CodecDelay: 0x56aa,
	SeekPreRoll: 0x56bb,
	Segment: 0x18538067,
	Cluster: 0x1f43b675,
	Timestamp: 0xe7,
	SimpleBlock: 0xa3,
	BlockGroup: 0xa0,
	Block: 0xa1,
	DiscardPadding: 0x75a2
};

function makeOpusHead(preSkipSamples) {
	let head = new Uint8Array(19);
	head.set([0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64], 0); // "OpusHead"
	head[8] = 1; // version
	head[9] = 1; // channels
	head[10] = preSkipSamples & 0xff; // pre-skip, little-endian uint16
	head[11] = (preSkipSamples >> 8) & 0xff;
	head[12] = 0x80;
	head[13] = 0xbb; // input sample rate 48000 (0xbb80)
	return head;
}

function readVint(bytes, position, keepMarker) {
	let marker = 0x80;
	let length = 1;
	while (length <= 8 && !(bytes[position] & marker)) {
		marker >>= 1;
		length++;
	}
	assert.ok(marker !== 0 && position + length <= bytes.length, 'malformed EBML variable-length integer');

	let value = keepMarker ? bytes[position] : bytes[position] & (marker - 1);
	for (let i = 1; i < length; i++) value = value * 256 + bytes[position + i];
	return [value, length];
}

function parseElements(bytes, start = 0, end = bytes.length) {
	let elements = [];
	let position = start;
	while (position < end) {
		let [id, idLength] = readVint(bytes, position, true);
		let [size, sizeLength] = readVint(bytes, position + idLength, false);
		let dataStart = position + idLength + sizeLength;
		let dataEnd = dataStart + size;
		assert.ok(dataEnd <= end, 'EBML element overruns its parent');
		elements.push({ id, from: dataStart, until: dataEnd, bytes: bytes.subarray(dataStart, dataEnd) });
		position = dataEnd;
	}
	return elements;
}

const children = element => parseElements(element.bytes, 0, element.bytes.length);

function find(elements, id) {
	let element = elements.find(x => x.id === id);
	assert.ok(element, `missing EBML element 0x${id.toString(16)}`);
	return element;
}

function asUnsignedInt(bytes) {
	let value = 0n;
	for (let byte of bytes) value = value * 256n + BigInt(byte);
	return value;
}

function asSignedInt(bytes) {
	return BigInt.asIntN(bytes.length * 8, asUnsignedInt(bytes));
}

function parseDocument(target) {
	let bytes = Buffer.from(target.buffer);
	let topLevel = parseElements(bytes);
	let segment = find(topLevel, EBML_ID.Segment);
	let segmentChildren = children(segment);
	return { bytes, segmentChildren };
}

function muxTwoPacketAudio(extraAudioOptions = {}) {
	let packet1 = new Uint8Array([0xf8, 0xff, 0xfe]);
	let packet2 = new Uint8Array([0x42, 0x99, 0x13]);
	let head = makeOpusHead(PRE_SKIP_SAMPLES);
	let target = new ArrayBufferTarget();
	let muxer = new Muxer({
		target,
		audio: {
			codec: 'A_OPUS',
			numberOfChannels: 1,
			sampleRate: SAMPLE_RATE,
			...extraAudioOptions
		}
	});
	return { packet1, packet2, head, target, muxer };
}

test('Opus trim', () => {
	let { packet1, packet2, head, target, muxer } = muxTwoPacketAudio({
		opusTrim: { preSkipSamples: PRE_SKIP_SAMPLES }
	});

	// First packet: encoded timestamp 0 is allowed; pre-skip lives only in the container, not in packet timestamps.
	muxer.addAudioChunkRaw(
		packet1, 'key', 0,
		{ decoderConfig: { description: head } },
		{ decodedSamples: PACKET_SAMPLES }
	);
	// Final packet carries 188 samples of end padding; timing without the field defaults the padding to 0.
	muxer.addAudioChunkRaw(
		packet2, 'key', 20000,
		undefined,
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: DISCARD_SAMPLES }
	);
	muxer.finalize();

	let { segmentChildren } = parseDocument(target);

	// --- TrackEntry: CodecDelay (whole nanoseconds) and the fixed 80 ms SeekPreRoll ---
	let tracks = find(segmentChildren, EBML_ID.Tracks);
	let trackEntry = find(children(tracks), EBML_ID.TrackEntry);
	let trackFields = children(trackEntry);

	assert.equal(asUnsignedInt(find(trackFields, EBML_ID.CodecDelay).bytes), 6500000n);
	assert.equal(asUnsignedInt(find(trackFields, EBML_ID.SeekPreRoll).bytes), 80000000n);
	// The compressed OpusHead is kept as the CodecPrivate, untouched.
	assert.deepEqual(find(trackFields, EBML_ID.CodecPrivate).bytes, Buffer.from(head));

	// --- Clusters: first packet stays a SimpleBlock, padded final packet goes into a BlockGroup ---
	let clusterElements = segmentChildren.filter(x => x.id === EBML_ID.Cluster);
	assert.equal(clusterElements.length, 1);
	let clusterChildren = children(clusterElements[0]);
	assert.deepEqual(clusterChildren.map(x => x.id), [
		EBML_ID.Timestamp,
		EBML_ID.SimpleBlock,
		EBML_ID.BlockGroup
	]);

	let simpleBlock = clusterChildren[1];
	let blockGroup = clusterChildren[2];

	// The compressed payloads are preserved byte-for-byte behind the 4-byte block prelude.
	assert.deepEqual(simpleBlock.bytes.subarray(4), Buffer.from(packet1));
	let blockGroupFields = children(blockGroup);
	let block = find(blockGroupFields, EBML_ID.Block);
	assert.deepEqual(block.bytes.subarray(4), Buffer.from(packet2));

	// DiscardPadding is a signed integer of whole nanoseconds (188 samples -> 3916667 ns).
	let discardPadding = find(blockGroupFields, EBML_ID.DiscardPadding);
	assert.equal(asSignedInt(discardPadding.bytes), 3916667n);

	// --- Segment Info: duration reflects the true presentation tail ---
	let info = find(segmentChildren, EBML_ID.Info);
	let infoFields = children(info);
	assert.equal(asUnsignedInt(find(infoFields, EBML_ID.TimestampScale).bytes), 1000000n);
	let duration = find(infoFields, EBML_ID.Duration);
	assert.equal(duration.bytes.length, 8);
	// 20 ms + 20 ms - 6.5 ms pre-skip - 3.916667 ms end trim = 29.583333 ms
	assert.ok(Math.abs(duration.bytes.readDoubleBE(0) - 29.583333) < 1e-6);
});

test('Opus trim rejects invalid options, headers and timing without mutating state', () => {
	// Construction-time constraints: only non-streaming ArrayBufferTarget, A_OPUS, 48 kHz.
	assert.throws(() => new Muxer({
		target: new ArrayBufferTarget(),
		audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: SAMPLE_RATE, opusTrim: { preSkipSamples: -1 } }
	}));
	assert.throws(() => new Muxer({
		target: new ArrayBufferTarget(),
		streaming: true,
		audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: SAMPLE_RATE, opusTrim: { preSkipSamples: 312 } }
	}));
	assert.throws(() => new Muxer({
		target: new StreamTarget({ onData: () => {} }),
		audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: SAMPLE_RATE, opusTrim: { preSkipSamples: 312 } }
	}));
	assert.throws(() => new Muxer({
		target: new ArrayBufferTarget(),
		audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: 44100, opusTrim: { preSkipSamples: 312 } }
	}));
	assert.throws(() => new Muxer({
		target: new ArrayBufferTarget(),
		audio: { codec: 'V_VP9', numberOfChannels: 1, sampleRate: SAMPLE_RATE, opusTrim: { preSkipSamples: 312 } }
	}));

	let { packet1, packet2, head, target, muxer } = muxTwoPacketAudio({
		opusTrim: { preSkipSamples: PRE_SKIP_SAMPLES }
	});

	// addAudioChunk is refused outright while trimming is enabled.
	assert.throws(() => muxer.addAudioChunk({}), /addAudioChunk cannot be used while Opus trimming is enabled/);

	// The first packet requires a legal OpusHead matching the configured pre-skip.
	let badHead = head.slice();
	badHead[10] = 55;
	assert.throws(() => muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: badHead } }, { decodedSamples: PACKET_SAMPLES }
	));
	let corruptHead = head.slice();
	corruptHead[0] = 0x00;
	assert.throws(() => muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: corruptHead } }, { decodedSamples: PACKET_SAMPLES }
	));
	assert.throws(() => muxer.addAudioChunkRaw(packet1, 'key', 0, undefined, { decodedSamples: PACKET_SAMPLES }));

	// Timing validation: timing object required, padding must stay below the decoded sample count.
	assert.throws(() => muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: head } }
	));
	assert.throws(() => muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: head } }, { decodedSamples: 960.5 }
	));
	assert.throws(() => muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: head } },
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: PACKET_SAMPLES }
	));

	// All rejections happened before the first valid chunk: state is untouched and muxing still succeeds.
	muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: head } }, { decodedSamples: PACKET_SAMPLES }
	);
	assert.throws(() => muxer.addAudioChunkRaw(
		packet2, 'key', 20000, undefined,
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: PACKET_SAMPLES + 1 }
	));
	muxer.addAudioChunkRaw(
		packet2, 'key', 20000, undefined,
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: DISCARD_SAMPLES }
	);
	// A positive discard marks the end of the track; another packet is rejected.
	assert.throws(() => muxer.addAudioChunkRaw(
		packet2, 'key', 40000, undefined, { decodedSamples: PACKET_SAMPLES }
	));
	muxer.finalize();

	let { segmentChildren } = parseDocument(target);
	let cluster = find(segmentChildren, EBML_ID.Cluster);
	assert.deepEqual(children(cluster).map(x => x.id), [
		EBML_ID.Timestamp, EBML_ID.SimpleBlock, EBML_ID.BlockGroup
	]);
});

test('Plain Opus muxing without opusTrim is unchanged', () => {
	let { packet1, packet2, head, target, muxer } = muxTwoPacketAudio();
	muxer.addAudioChunkRaw(packet1, 'key', 0, { decoderConfig: { description: head } });
	muxer.addAudioChunkRaw(packet2, 'key', 20000);
	muxer.finalize();

	let bytes = Buffer.from(target.buffer);
	let { segmentChildren } = parseDocument(target);

	// Both packets remain SimpleBlocks; no BlockGroup and no trim-specific elements are written.
	let cluster = find(segmentChildren, EBML_ID.Cluster);
	assert.deepEqual(children(cluster).map(x => x.id), [EBML_ID.Timestamp, EBML_ID.SimpleBlock, EBML_ID.SimpleBlock]);
	for (let id of [EBML_ID.CodecDelay, EBML_ID.SeekPreRoll, EBML_ID.DiscardPadding]) {
		assert.equal(bytes.indexOf(Buffer.from([id >> 8, id & 0xff])), -1);
	}

	// Streaming targets are unaffected by the new option as long as trimming is not requested.
	let streamed = [];
	let streamMuxer = new Muxer({
		target: new StreamTarget({ onData: (data, position) => streamed.push({ data, position }) }),
		streaming: true,
		audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: SAMPLE_RATE }
	});
	streamMuxer.addAudioChunkRaw(packet1, 'key', 0, { decoderConfig: { description: head } });
	streamMuxer.addAudioChunkRaw(packet2, 'key', 20000);
	streamMuxer.finalize();
	assert.ok(streamed.length > 0);
});

test('Opus trim with interleaved video chunk delivery', () => {
	let packet1 = new Uint8Array([0xf8, 0xff, 0xfe]);
	let packet2 = new Uint8Array([0x42, 0x99, 0x13]);
	let videoKey = new Uint8Array([0x99, 0x01]);
	let videoDelta = new Uint8Array([0x99, 0x02]);
	let head = makeOpusHead(PRE_SKIP_SAMPLES);

	let target = new ArrayBufferTarget();
	let muxer = new Muxer({
		target,
		video: { codec: 'V_VP9', width: 2, height: 2 },
		audio: {
			codec: 'A_OPUS',
			numberOfChannels: 1,
			sampleRate: SAMPLE_RATE,
			opusTrim: { preSkipSamples: PRE_SKIP_SAMPLES }
		}
	});

	// Audio arrives first and gets queued; video chunks later flush it, exercising the interlacing queues.
	muxer.addAudioChunkRaw(
		packet1, 'key', 0, { decoderConfig: { description: head } }, { decodedSamples: PACKET_SAMPLES }
	);
	muxer.addVideoChunkRaw(videoKey, 'key', 0);
	muxer.addAudioChunkRaw(
		packet2, 'key', 20000, undefined,
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: DISCARD_SAMPLES }
	);
	muxer.addVideoChunkRaw(videoDelta, 'delta', 20000);
	muxer.finalize();

	let { segmentChildren } = parseDocument(target);
	let cluster = find(segmentChildren, EBML_ID.Cluster);
	let clusterChildren = children(cluster);

	// Timestamp, audio SimpleBlock (track 2), video SimpleBlock (track 1), audio BlockGroup, video SimpleBlock.
	assert.deepEqual(clusterChildren.map(x => x.id), [
		EBML_ID.Timestamp,
		EBML_ID.SimpleBlock,
		EBML_ID.SimpleBlock,
		EBML_ID.BlockGroup,
		EBML_ID.SimpleBlock
	]);
	assert.equal(clusterChildren[1].bytes[0], 0x82); // audio track number
	assert.equal(clusterChildren[2].bytes[0], 0x81); // video track number
	assert.deepEqual(clusterChildren[1].bytes.subarray(4), Buffer.from(packet1));

	let blockGroupFields = children(clusterChildren[3]);
	assert.equal(asSignedInt(find(blockGroupFields, EBML_ID.DiscardPadding).bytes), 3916667n);
	assert.deepEqual(find(blockGroupFields, EBML_ID.Block).bytes.subarray(4), Buffer.from(packet2));
	assert.deepEqual(clusterChildren[4].bytes.subarray(4), Buffer.from(videoDelta));

	// Duration is the max of the video track end and the audio presentation tail after delay and trim.
	let info = find(segmentChildren, EBML_ID.Info);
	let duration = find(children(info), EBML_ID.Duration);
	assert.ok(Math.abs(duration.bytes.readDoubleBE(0) - 29.583333) < 1e-6);
});

test('Opus header parsing and sample conversion helpers', () => {
	assert.equal(readOpusHeadPreSkip(makeOpusHead(PRE_SKIP_SAMPLES)), PRE_SKIP_SAMPLES);
	assert.equal(readOpusHeadPreSkip(makeOpusHead(0xffff)), 0xffff);
	assert.throws(() => readOpusHeadPreSkip(new Uint8Array(18)), /OpusHead/);
	let badMagic = makeOpusHead(312);
	badMagic[0] = 0;
	assert.throws(() => readOpusHeadPreSkip(badMagic), /OpusHead/);
	let badVersion = makeOpusHead(312);
	badVersion[8] = 2;
	assert.throws(() => readOpusHeadPreSkip(badVersion), /OpusHead/);

	// Whole nanoseconds, nearest integer; never rounded to whole milliseconds.
	assert.equal(samplesToNanoseconds(PRE_SKIP_SAMPLES, SAMPLE_RATE), 6500000);
	assert.equal(samplesToNanoseconds(DISCARD_SAMPLES, SAMPLE_RATE), 3916667);
	assert.equal(samplesToNanoseconds(1, SAMPLE_RATE), 20833); // 20833.333... rounds to 20833 ns
	assert.equal(samplesToNanoseconds(3, SAMPLE_RATE), 62500); // 62500 ns exactly

	assert.deepEqual(
		validateAudioChunkTiming({ decodedSamples: PACKET_SAMPLES }),
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: 0 }
	);
	assert.deepEqual(
		validateAudioChunkTiming({ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: DISCARD_SAMPLES }),
		{ decodedSamples: PACKET_SAMPLES, discardPaddingSamples: DISCARD_SAMPLES }
	);
	assert.throws(() => validateAudioChunkTiming(undefined));
	assert.throws(() => validateAudioChunkTiming({ decodedSamples: 0 }));
	assert.throws(() => validateAudioChunkTiming({ decodedSamples: 10, discardPaddingSamples: 10 }));
	assert.throws(() => validateAudioChunkTiming({ decodedSamples: 10, discardPaddingSamples: -1 }));
});
