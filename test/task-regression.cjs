'use strict';

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { Muxer, ArrayBufferTarget, StreamTarget } = require('../.task-build/index.js');

// ---------------------------------------------------------------------------
// Test fixtures
// ---------------------------------------------------------------------------

const OPUS_MAGIC = [0x4f, 0x70, 0x75, 0x73, 0x48, 0x65, 0x61, 0x64]; // "OpusHead"
const PACKET_1 = new Uint8Array([0xf8, 0xff, 0xfe]);
const PACKET_2 = new Uint8Array([0xf8, 0xff, 0xfd]);
const VIDEO_KEY = new Uint8Array([0x10, 0x00, 0x01]);
const VIDEO_DELTA = new Uint8Array([0x10, 0x00, 0x02]);

/** Builds a minimal 19-byte Opus identification header with the given pre-skip. */
function makeOpusHead(preSkipSamples = 312) {
	return new Uint8Array([
		...OPUS_MAGIC,
		1, // version
		1, // channel count
		preSkipSamples & 0xff, (preSkipSamples >> 8) & 0xff, // pre-skip, uint16 little-endian
		0x80, 0xbb, 0x00, 0x00, // input sample rate, 48000 Hz, uint32 little-endian
		0x00, 0x00, // output gain
		0x00 // channel mapping family
	]);
}

const audioOptions = (extra = {}) => ({
	codec: 'A_OPUS',
	numberOfChannels: 1,
	sampleRate: 48000,
	opusTrim: { preSkipSamples: 312 },
	...extra
});

// ---------------------------------------------------------------------------
// Minimal recursive EBML reader
// ---------------------------------------------------------------------------

const MASTER_IDS = new Set([
	0x1a45dfa3, // EBML
	0x114d9b74, // SeekHead
	0x4dbb, // Seek
	0x1549a966, // Info
	0x1654ae6b, // Tracks
	0xae, // TrackEntry
	0xe0, // Video
	0xe1, // Audio
	0x55b0, // Colour
	0x18538067, // Segment
	0x1f43b675, // Cluster
	0xa0, // BlockGroup
	0x75a1, // BlockAdditions
	0x1c53bb6b, // Cues
	0xbb, // CuePoint
	0xb7 // CueTrackPositions
]);

function readVarInt(bytes, position, keepMarker) {
	let length = 1;
	let marker = 0x80;
	while (length <= 8 && !(bytes[position] & marker)) {
		marker >>= 1;
		length++;
	}
	assert.ok(marker !== 0, 'malformed EBML variable-length integer');
	let value = keepMarker ? bytes[position] : bytes[position] & ~marker;
	for (let i = 1; i < length; i++) value = value * 256 + bytes[position + i];
	assert.ok(Number.isSafeInteger(value));
	return { value, length };
}

function parseElements(bytes, start = 0, end = bytes.length) {
	const elements = [];
	let position = start;
	while (position < end) {
		const id = readVarInt(bytes, position, true);
		const size = readVarInt(bytes, position + id.length, false);
		const dataStart = position + id.length + size.length;
		const dataEnd = dataStart + size.value;
		assert.ok(dataEnd <= end && dataEnd > position, 'element overruns its parent');
		const node = {
			id: id.value,
			dataStart,
			dataEnd,
			raw: bytes.subarray(dataStart, dataEnd),
			children: []
		};
		if (MASTER_IDS.has(node.id)) node.children = parseElements(bytes, dataStart, dataEnd);
		elements.push(node);
		position = dataEnd;
	}
	return elements;
}

function* walk(nodes) {
	for (const node of nodes) {
		yield node;
		if (node.children) yield* walk(node.children);
	}
}

function asNodeList(input) {
	return Array.isArray(input) ? input : [input];
}

function findAll(input, id) {
	return [...walk(asNodeList(input))].filter(node => node.id === id);
}

function findOne(root, id) {
	const matches = findAll(root, id);
	assert.equal(matches.length, 1, `expected exactly one EBML element 0x${id.toString(16)}`);
	return matches[0];
}

function unsignedInteger(node) {
	let value = 0n;
	for (const byte of node.raw) value = value * 256n + BigInt(byte);
	return value;
}

function signedInteger(node) {
	let value = 0n;
	for (const byte of node.raw) value = value * 256n + BigInt(byte);
	return BigInt.asIntN(node.raw.length * 8, value);
}

function float64(node) {
	assert.equal(node.raw.length, 8);
	return Buffer.from(node.raw).readDoubleBE(0);
}

function parseOutput(target) {
	const bytes = Buffer.from(target.buffer);
	assert.equal(bytes.subarray(0, 4).toString('hex'), '1a45dfa3');
	return parseElements(bytes);
}

/** Returns the direct media blocks (SimpleBlock / BlockGroup) of every cluster in file order. */
function mediaBlocksInOrder(root) {
	const blocks = [];
	for (const cluster of findAll(root, 0x1f43b675)) {
		for (const child of cluster.children) {
			if (child.id === 0xa3 || child.id === 0xa0) blocks.push(child);
		}
	}
	return blocks;
}

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

test('Opus trim', async (t) => {
	await t.test('writes CodecDelay, SeekPreRoll, DiscardPadding and a sample-accurate duration', () => {
		const target = new ArrayBufferTarget();
		const muxer = new Muxer({ target, audio: audioOptions() });
		const head = makeOpusHead();

		muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: head } },
			{ decodedSamples: 960 });
		muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
			{ decodedSamples: 960, discardPaddingSamples: 188 });
		muxer.finalize();

		const root = parseOutput(target);
		const segment = findOne(root, 0x18538067);

		// --- TrackEntry: CodecDelay (pre-skip) and fixed 80 ms SeekPreRoll -----------------------------
		const trackEntries = findAll(segment, 0xae);
		assert.equal(trackEntries.length, 1);
		const audioTrack = trackEntries[0];
		assert.equal(unsignedInteger(findOne(audioTrack, 0x83)), 2n); // TrackType = audio
		assert.equal(unsignedInteger(findOne(audioTrack, 0x56aa)), 6500000n); // CodecDelay: round(312 * 1e9 / 48000)
		assert.equal(unsignedInteger(findOne(audioTrack, 0x56bb)), 80000000n); // SeekPreRoll: 80 ms

		// CodecPrivate keeps the original OpusHead bytes verbatim.
		const codecPrivate = findOne(audioTrack, 0x63a2);
		assert.deepEqual(Array.from(codecPrivate.raw.subarray(0, 8)), OPUS_MAGIC);
		assert.equal(codecPrivate.raw[10] | (codecPrivate.raw[11] << 8), 312);

		// --- Blocks: one SimpleBlock for packet 1, one BlockGroup for the trimmed final packet --------
		const blocks = mediaBlocksInOrder(segment);
		assert.equal(blocks.length, 2);
		const [firstBlock, lastBlock] = blocks;

		assert.equal(firstBlock.id, 0xa3); // SimpleBlock
		assert.equal(firstBlock.raw[0], 0x82); // audio track number 2
		assert.deepEqual(Array.from(firstBlock.raw.subarray(4)), Array.from(PACKET_1));

		assert.equal(lastBlock.id, 0xa0); // BlockGroup
		assert.equal(findAll(segment, 0xa0).length, 1);
		assert.equal(findAll(segment, 0xa3).length, 1);

		const block = findOne(lastBlock, 0xa1);
		assert.equal(block.raw[0], 0x82);
		assert.deepEqual(Array.from(block.raw.subarray(4)), Array.from(PACKET_2)); // payload untouched

		// DiscardPadding is a signed integer: round(188 * 1e9 / 48000) = 3916667 ns.
		assert.equal(signedInteger(findOne(lastBlock, 0x75a2)), 3916667n);

		// --- Segment Info duration: true presentation tail, kept at nanosecond precision --------------
		const info = findOne(segment, 0x1549a966);
		const duration = float64(findOne(info, 0x4489));
		// (last packet end) - pre-skip - end discard, all in ns, expressed in TimestampScale units (ms).
		const expectedDurationNs = 20000000 + 20000000 - 6500000 - 3916667;
		assert.ok(Math.abs(duration - expectedDurationNs / 1_000_000) < 1e-9);
		assert.ok(Math.abs(duration - 29.583333) < 1e-6);
	});

	await t.test('leaves plain (non-trimmed) Opus muxing on the SimpleBlock path', () => {
		const target = new ArrayBufferTarget();
		const muxer = new Muxer({
			target,
			audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: 48000 }
		});

		muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: makeOpusHead() } });
		muxer.addAudioChunkRaw(PACKET_2, 'key', 20000);
		muxer.finalize();

		const root = parseOutput(target);
		const segment = findOne(root, 0x18538067);

		assert.equal(findAll(segment, 0x56aa).length, 0); // no CodecDelay
		assert.equal(findAll(segment, 0x56bb).length, 0); // no SeekPreRoll
		assert.equal(findAll(segment, 0x75a2).length, 0); // no DiscardPadding
		assert.equal(findAll(segment, 0xa0).length, 0); // no BlockGroup
		const simpleBlocks = findAll(segment, 0xa3);
		assert.equal(simpleBlocks.length, 2);
		assert.deepEqual(Array.from(simpleBlocks[0].raw.subarray(4)), Array.from(PACKET_1));
		assert.deepEqual(Array.from(simpleBlocks[1].raw.subarray(4)), Array.from(PACKET_2));

		// Legacy duration behaviour: the last packet's millisecond timestamp.
		const duration = float64(findOne(findOne(segment, 0x1549a966), 0x4489));
		assert.equal(duration, 20);
	});

	await t.test('interleaves trimmed audio with video chunks and takes the max track end', () => {
		const target = new ArrayBufferTarget();
		const muxer = new Muxer({
			target,
			video: { codec: 'V_VP8', width: 2, height: 2 },
			audio: audioOptions()
		});
		const head = makeOpusHead();

		muxer.addVideoChunkRaw(VIDEO_KEY, 'key', 0);
		muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: head } },
			{ decodedSamples: 960 });
		muxer.addVideoChunkRaw(VIDEO_DELTA, 'delta', 33000);
		muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
			{ decodedSamples: 960, discardPaddingSamples: 188 });
		muxer.finalize();

		const root = parseOutput(target);
		const segment = findOne(root, 0x18538067);

		// Two track entries: video (type 1) and audio (type 2); only audio carries Opus trim elements.
		const tracks = findAll(segment, 0xae);
		assert.equal(tracks.length, 2);
		const videoTrack = tracks.find(entry => unsignedInteger(findOne(entry, 0x83)) === 1n);
		const audioTrack = tracks.find(entry => unsignedInteger(findOne(entry, 0x83)) === 2n);
		assert.ok(videoTrack && audioTrack);
		assert.equal(findAll(videoTrack, 0x56aa).length, 0);
		assert.equal(unsignedInteger(findOne(audioTrack, 0x56aa)), 6500000n);
		assert.equal(unsignedInteger(findOne(audioTrack, 0x56bb)), 80000000n);

		// Block ordering follows the existing interlacing: video0, audio0, audio1, video1. Only the final
		// trimmed audio packet becomes a BlockGroup; video stays on SimpleBlocks.
		const blocks = mediaBlocksInOrder(segment);
		assert.deepEqual(blocks.map(block => block.id), [0xa3, 0xa3, 0xa0, 0xa3]);
		assert.deepEqual(Array.from(blocks[0].raw.subarray(4)), Array.from(VIDEO_KEY));
		assert.deepEqual(Array.from(blocks[1].raw.subarray(4)), Array.from(PACKET_1));
		assert.deepEqual(Array.from(findOne(blocks[2], 0xa1).raw.subarray(4)), Array.from(PACKET_2));
		assert.deepEqual(Array.from(blocks[3].raw.subarray(4)), Array.from(VIDEO_DELTA));
		assert.equal(signedInteger(findOne(blocks[2], 0x75a2)), 3916667n);

		// Duration is the max of the video end (33 ms) and the audio presentation end (~29.583333 ms).
		const duration = float64(findOne(findOne(segment, 0x1549a966), 0x4489));
		assert.equal(duration, 33);
	});

	await t.test('rejects invalid input without mutating the queues or the written output', () => {
		// addAudioChunk is refused outright while trimming is enabled, and the muxer stays usable.
		{
			const muxer = new Muxer({ target: new ArrayBufferTarget(), audio: audioOptions() });
			assert.throws(() => muxer.addAudioChunk(undefined), /opusTrim/);
			muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: makeOpusHead() } },
				{ decodedSamples: 960 });
			muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
				{ decodedSamples: 960, discardPaddingSamples: 188 });
			muxer.finalize();
			assert.ok(muxer.target.buffer.byteLength > 0);
		}

		// A mismatched OpusHead pre-skip is rejected and no packet lands in the file.
		{
			const target = new ArrayBufferTarget();
			const muxer = new Muxer({ target, audio: audioOptions() });
			const badHead = makeOpusHead(300);
			assert.throws(
				() => muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: badHead } },
					{ decodedSamples: 960 }),
				/pre-skip mismatch/
			);

			// Recover with a valid header; the failed packet left no trace.
			muxer.addAudioChunkRaw(PACKET_1, 'key', 0, { decoderConfig: { description: makeOpusHead() } },
				{ decodedSamples: 960 });
			muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
				{ decodedSamples: 960, discardPaddingSamples: 188 });
			muxer.finalize();

			const segment = findOne(parseOutput(target), 0x18538067);
			assert.equal(findAll(segment, 0xa3).length, 1);
			assert.equal(findAll(segment, 0xa0).length, 1);
		}

		// Missing timing, discard >= decoded samples, and packets after the final one are all rejected.
		{
			const target = new ArrayBufferTarget();
			const muxer = new Muxer({ target, audio: audioOptions() });
			const meta = { decoderConfig: { description: makeOpusHead() } };

			assert.throws(() => muxer.addAudioChunkRaw(PACKET_1, 'key', 0, meta), /timing/);
			muxer.addAudioChunkRaw(PACKET_1, 'key', 0, meta, { decodedSamples: 960 });

			assert.throws(
				() => muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
					{ decodedSamples: 960, discardPaddingSamples: 960 }),
				/smaller than/
			);
			muxer.addAudioChunkRaw(PACKET_2, 'key', 20000, undefined,
				{ decodedSamples: 960, discardPaddingSamples: 188 });

			assert.throws(() => muxer.addAudioChunkRaw(PACKET_1, 'key', 40000, undefined,
				{ decodedSamples: 960 }), /final packet/);
			muxer.finalize();

			const segment = findOne(parseOutput(target), 0x18538067);
			assert.equal(findAll(segment, 0xa3).length, 1);
			assert.equal(findAll(segment, 0xa0).length, 1);
		}

		// A first packet without an OpusHead description cannot be trimmed.
		{
			const muxer = new Muxer({ target: new ArrayBufferTarget(), audio: audioOptions() });
			assert.throws(
				() => muxer.addAudioChunkRaw(PACKET_1, 'key', 0, undefined, { decodedSamples: 960 }),
				/OpusHead/
			);
		}
	});

	await t.test('rejects unsupported trimming configurations at construction time', () => {
		const baseAudio = { numberOfChannels: 1, sampleRate: 48000, opusTrim: { preSkipSamples: 312 } };

		assert.throws(() => new Muxer({
			target: new ArrayBufferTarget(),
			streaming: true,
			audio: { codec: 'A_OPUS', ...baseAudio }
		}), /non-streaming/);

		assert.throws(() => new Muxer({
			target: new StreamTarget({ onData: (data, position) => {} }),
			audio: { codec: 'A_OPUS', ...baseAudio }
		}), /ArrayBufferTarget/);

		assert.throws(() => new Muxer({
			target: new ArrayBufferTarget(),
			audio: { codec: 'A_VORBIS', ...baseAudio }
		}), /A_OPUS/);

		assert.throws(() => new Muxer({
			target: new ArrayBufferTarget(),
			audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: 24000,
				opusTrim: { preSkipSamples: 312 } }
		}), /48000/);

		assert.throws(() => new Muxer({
			target: new ArrayBufferTarget(),
			audio: { codec: 'A_OPUS', numberOfChannels: 1, sampleRate: 48000,
				opusTrim: { preSkipSamples: -1 } }
		}), TypeError);
	});
});
