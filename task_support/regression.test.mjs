import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Muxer, ArrayBufferTarget, StreamTarget } from '../src/index.ts';
import { check } from './taskcheck.mjs';

const US = 1_000_000; // microseconds per second
const VIDEO_TIMESCALE = 57600; // Default video timescale when no frameRate is configured
const AUDIO_TIMESCALE = 48000;
const SAMPLE_US = 100000; // 100 ms samples used across the tests
const VIDEO_STEP = VIDEO_TIMESCALE / 10; // 5760 units per 100 ms sample
const AUDIO_STEP = AUDIO_TIMESCALE / 10; // 4800 units per 100 ms sample

const AVC_CONFIG = {
	decoderConfig: { codec: 'avc1.42001e', description: new Uint8Array([1, 2, 3, 4, 5, 6, 7]) }
};

// ---------------------------------------------------------------------------
// Minimal fragmented MP4 parser. It walks the top-level boxes and every
// consecutive moof, preserving the moof -> traf grouping, and reports each
// track's id, absolute decode time (tfdt) and effective per-sample durations
// (explicit trun entries, or the tfhd default when trun omits them).
// ---------------------------------------------------------------------------

function parseBoxes(bytes, at = 0, end = bytes.length) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const boxes = [];
	while (at + 8 <= end) {
		let size = view.getUint32(at);
		const type = String.fromCharCode(...bytes.subarray(at + 4, at + 8));
		let header = 8;
		if (size === 1) {
			size = Number(view.getBigUint64(at + 8));
			header = 16;
		}
		if (!Number.isFinite(size) || size < 8 || at + size > end) break;
		boxes.push({ type, start: at, size, header, contentStart: at + header, contentEnd: at + size });
		at += size;
	}
	return boxes;
}

function childBoxes(bytes, box) {
	return parseBoxes(bytes, box.contentStart, box.contentEnd);
}

function fullBoxFlags(bytes, box) {
	return (bytes[box.contentStart + 1] << 16) | (bytes[box.contentStart + 2] << 8) | bytes[box.contentStart + 3];
}

function parseTraf(bytes, traf) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const entry = { trackId: null, baseDecodeTime: null, sampleCount: 0, sampleDurations: [] };
	let tfhdDefaultDuration = null;
	for (const sub of childBoxes(bytes, traf)) {
		const p0 = sub.contentStart;
		if (sub.type === 'tfhd') {
			const flags = fullBoxFlags(bytes, sub);
			let p = p0 + 4; // version + flags
			entry.trackId = view.getUint32(p); p += 4;
			if (flags & 0x00008) { tfhdDefaultDuration = view.getUint32(p); p += 4; }
			if (flags & 0x00010) p += 4; // default sample size
			if (flags & 0x00020) p += 4; // default sample flags
		} else if (sub.type === 'tfdt') {
			const version = bytes[p0];
			entry.baseDecodeTime = version === 1
				? Number(view.getBigUint64(p0 + 4))
				: view.getUint32(p0 + 4);
		} else if (sub.type === 'trun') {
			const flags = fullBoxFlags(bytes, sub);
			let p = p0 + 4; // version + flags
			entry.sampleCount = view.getUint32(p); p += 4;
			if (flags & 0x0001) p += 4; // data offset
			if (flags & 0x0004) p += 4; // first sample flags
			const durations = [];
			for (let i = 0; i < entry.sampleCount; i++) {
				if (flags & 0x0100) { durations.push(view.getUint32(p)); p += 4; }
				if (flags & 0x0200) p += 4; // sample size
				if (flags & 0x0400) p += 4; // sample flags
				if (flags & 0x0800) p += 4; // composition time offset
			}
			entry.sampleDurations = flags & 0x0100
				? durations
				: new Array(entry.sampleCount).fill(tfhdDefaultDuration);
		}
	}
	return entry;
}

/** Returns one entry per moof, each holding the trafs (track runs) inside that fragment. */
function parseMoofs(bytes) {
	return parseBoxes(bytes)
		.filter(box => box.type === 'moof')
		.map(moof => ({ trafs: childBoxes(bytes, moof).filter(box => box.type === 'traf').map(traf => parseTraf(bytes, traf)) }));
}

/** Flat list of every track run across all consecutive moofs. */
function parseTrafs(bytes) {
	return parseMoofs(bytes).flatMap(moof => moof.trafs);
}

function moovTrackIds(bytes) {
	const moov = parseBoxes(bytes).find(box => box.type === 'moov');
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const ids = [];
	if (!moov) return ids;
	for (const trak of childBoxes(bytes, moov).filter(box => box.type === 'trak')) {
		const tkhd = childBoxes(bytes, trak).find(box => box.type === 'tkhd');
		const version = bytes[tkhd.contentStart];
		// version/flags (4) + creation time (4 or 8) + modification time (4 or 8), then track id
		const idOffset = version === 1 ? 4 + 16 : 4 + 8;
		ids.push(view.getUint32(tkhd.contentStart + idOffset));
	}
	return ids;
}

function assemble(writes) {
	const length = Math.max(0, ...writes.map(w => w.position + w.data.length));
	const all = new Uint8Array(length);
	for (const w of writes) all.set(w.data, w.position);
	return all;
}

/**
 * Asserts that a track's runs tile the timeline contiguously: every fragment's decode time picks up exactly where
 * the previous one ended, all sample durations equal the declared per-sample duration, and the total sample count
 * matches. Returns the final end time in timescale units.
 */
function expectContiguousTrack(trafs, expectedDuration, expectedSampleCount, label) {
	let cursor = 0;
	let totalSamples = 0;
	for (const traf of trafs) {
		check(traf.baseDecodeTime === cursor, `${label}: fragment decode time is contiguous at ${cursor}`);
		check(traf.sampleDurations.every(duration => duration === expectedDuration),
			`${label}: every sample keeps the declared duration of ${expectedDuration}`);
		cursor += traf.sampleDurations.reduce((sum, duration) => sum + duration, 0);
		totalSamples += traf.sampleCount;
	}
	check(totalSamples === expectedSampleCount, `${label}: expected ${expectedSampleCount} samples, got ${totalSamples}`);
	return cursor;
}

// ---------------------------------------------------------------------------
// endTrack lifecycle: idempotent ending, rejection of further samples, tail
// duration taken from the last declared sample, valid sealed output.
// ---------------------------------------------------------------------------

test('endTrack closes an audio track and rejects further samples before writing', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.addAudioChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, 21333);
	muxer.endTrack('audio');
	muxer.endTrack('audio'); // Repeated ending must be a safe no-op

	assert.throws(() => muxer.addAudioChunkRaw(new Uint8Array([9]), 'key', 21333, 21333));
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	check(bytes.byteLength > 32, 'finalized output is non-trivial');
	check(parseBoxes(bytes).map(b => b.type).join(',') === 'ftyp,moov,moof,mdat,mfra', 'expected single-fragment box layout');

	const trafs = parseTrafs(bytes);
	check(trafs.length === 1, 'exactly one track run for the ended audio track');
	check(trafs[0].trackId === 1, 'fragment belongs to the audio track id 1');
	check(trafs[0].baseDecodeTime === 0, 'first fragment decode time is zero');
	check(trafs[0].sampleCount === 1, 'no virtual samples are synthesized for the ended track');
	check(trafs[0].sampleDurations[0] === Math.round((21333 / US) * AUDIO_TIMESCALE),
		'tail duration matches the last declared sample without appended silence');
});

test('endTrack is rejected outside fragmented mode and for unknown tracks', () => {
	for (const fastStart of [false, 'in-memory']) {
		const muxer = new Muxer({
			target: new ArrayBufferTarget(),
			fastStart,
			audio: { codec: 'aac', numberOfChannels: 1, sampleRate: AUDIO_TIMESCALE }
		});
		assert.throws(() => muxer.endTrack('audio'), `endTrack throws for fastStart=${String(fastStart)}`);
	}

	const audioOnly = new Muxer({
		target: new ArrayBufferTarget(),
		fastStart: 'fragmented',
		audio: { codec: 'aac', numberOfChannels: 1, sampleRate: AUDIO_TIMESCALE }
	});
	assert.throws(() => audioOnly.endTrack('video'), 'ending a track that was never declared throws');
	assert.throws(() => audioOnly.endTrack('subtitles'), 'an invalid track kind throws');
});

test('a sample submitted to an ended video track throws before anything is written', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: { codec: 'avc', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});
	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, SAMPLE_US, AVC_CONFIG);
	muxer.addAudioChunkRaw(new Uint8Array([2]), 'key', 0, SAMPLE_US);
	muxer.endTrack('video');
	assert.throws(() => muxer.addVideoChunkRaw(new Uint8Array([3]), 'delta', SAMPLE_US, SAMPLE_US, AVC_CONFIG));
	muxer.finalize();

	const videoTrafs = parseTrafs(new Uint8Array(target.buffer)).filter(traf => traf.trackId === 1);
	check(videoTrafs.every(traf => traf.sampleCount === 1), 'the rejected video sample never reaches a fragment');
	check(videoTrafs.length === 1, 'only the one accepted video sample is written');
});

// ---------------------------------------------------------------------------
// Live streaming: video ends early, audio keeps flowing and must publish new
// fragments on its own before the overall finalize.
// ---------------------------------------------------------------------------

test('ended video lets active audio publish real-time fragments before finalize', () => {
	const writes = [];
	const streaming = new StreamTarget({
		onData: (data, position) => writes.push({ data: new Uint8Array(data), position })
	});
	const muxer = new Muxer({
		target: streaming,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'avc', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	// Real chunks submitted through the public raw API, one video frame and the first audio sample at t=0.
	muxer.addVideoChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, SAMPLE_US, AVC_CONFIG);
	muxer.addAudioChunkRaw(new Uint8Array([1]), 'key', 0, SAMPLE_US);
	muxer.endTrack('video');

	for (let i = 1; i <= 8; i++) {
		muxer.addAudioChunkRaw(new Uint8Array([i + 1]), 'key', i * SAMPLE_US, SAMPLE_US);
	}

	// The StreamTarget must already have produced new fragments before the overall finalize is called.
	const preFinalizeBytes = assemble(writes);
	const preMoofs = parseMoofs(preFinalizeBytes);
	check(preMoofs.length >= 2, 'StreamTarget received additional fragments before finalize');
	check(preMoofs[0].trafs.map(t => t.trackId).sort((a, b) => a - b).join(',') === '1,2',
		'the first fragment still interleaves both tracks');
	for (let i = 1; i < preMoofs.length; i++) {
		check(preMoofs[i].trafs.every(t => t.trackId === 2), `fragment ${i} past the ending is audio-only`);
	}

	const preVideoTrafs = preMoofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
	check(preVideoTrafs.length === 1, 'the ended video track appears in exactly one fragment');
	check(preVideoTrafs[0].baseDecodeTime === 0, 'the video decode time is unchanged by ending the track');
	check(preVideoTrafs[0].sampleDurations[0] === VIDEO_STEP, 'the video sample duration is unchanged');

	// Audio samples i=0..7 (8 samples) must be flushed contiguously before finalize; i=8 stays in the open fragment.
	const preAudioTrafs = preMoofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
	const preEnd = expectContiguousTrack(preAudioTrafs, AUDIO_STEP, 8, 'pre-finalize audio');
	check(preEnd === 8 * AUDIO_STEP, 'pre-finalize audio reaches the end of the eighth sample');

	muxer.finalize();
	const fullBytes = assemble(writes);
	check(moovTrackIds(fullBytes).join(',') === '1,2', 'moov retains both tracks that actually wrote samples');
	check(parseBoxes(fullBytes).at(-1).type === 'mfra', 'finalize still seals the stream with an mfra');

	const fullMoofs = parseMoofs(fullBytes);
	check(fullMoofs.slice(1).every(moof => moof.trafs.every(t => t.trackId === 2)), 'no video traf is written past the ending point');
	const fullAudioTrafs = fullMoofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
	const fullEnd = expectContiguousTrack(fullAudioTrafs, AUDIO_STEP, 9, 'full audio');
	check(fullEnd === 9 * AUDIO_STEP, 'the final audio sample keeps its declared duration with no appended silence');
	const fullVideoTrafs = fullMoofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
	check(fullVideoTrafs.length === 1 && fullVideoTrafs[0].baseDecodeTime === 0,
		'video timing stays anchored at the single pre-ending fragment');
});

// ---------------------------------------------------------------------------
// Symmetric case: audio ends early, video continues cutting fragments.
// ---------------------------------------------------------------------------

test('ended audio leaves later fragments video-only and preserves timing', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'avc', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US, AVC_CONFIG);
	muxer.addAudioChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US);
	muxer.endTrack('audio');
	for (let i = 1; i <= 4; i++) {
		muxer.addVideoChunkRaw(new Uint8Array([i]), 'key', i * SAMPLE_US, SAMPLE_US, AVC_CONFIG);
	}
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	const moofs = parseMoofs(bytes);
	check(moovTrackIds(bytes).join(',') === '1,2', 'both configured, non-empty tracks remain in moov');
	check(moofs[0].trafs.map(t => t.trackId).sort((a, b) => a - b).join(',') === '1,2',
		'the first fragment still holds both interlaced tracks');
	for (let i = 1; i < moofs.length; i++) {
		check(moofs[i].trafs.every(t => t.trackId === 1), `fragment ${i} after the ending is video-only`);
	}

	const audioTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
	check(audioTrafs.length === 1 && audioTrafs[0].sampleCount === 1, 'audio appears only in the first fragment');

	const videoTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
	const videoEnd = expectContiguousTrack(videoTrafs, VIDEO_STEP, 5, 'video');
	check(videoEnd === 5 * VIDEO_STEP, 'all five video frames tile the timeline after audio ended');
});

// ---------------------------------------------------------------------------
// A track ended before the first fragment never had a config published: it is
// omitted from moov/mfra instead of being rewritten later.
// ---------------------------------------------------------------------------

test('an empty track ended before the first fragment is omitted from moov and mfra', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: { codec: 'avc', width: 8, height: 8 },
		audio: { codec: 'aac', numberOfChannels: 1, sampleRate: AUDIO_TIMESCALE }
	});
	muxer.endTrack('video'); // No video sample ever submitted
	muxer.addAudioChunkRaw(new Uint8Array([9]), 'key', 0, SAMPLE_US);
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	check(parseBoxes(bytes).map(b => b.type).join(',') === 'ftyp,moov,moof,mdat,mfra', 'fragmented layout stays intact');
	check(moovTrackIds(bytes).join(',') === '2', 'moov omits the never-used video track');
	const trafs = parseTrafs(bytes);
	check(trafs.length === 1 && trafs[0].trackId === 2, 'only the active audio track gets a fragment');
	check(trafs[0].baseDecodeTime === 0 && trafs[0].sampleDurations[0] === AUDIO_STEP,
		'audio timing is unaffected by the omitted track');
});

test('every track ended before the first fragment yields no phantom moov or moof', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: { codec: 'avc', width: 8, height: 8 },
		audio: { codec: 'aac', numberOfChannels: 1, sampleRate: AUDIO_TIMESCALE }
	});
	muxer.endTrack('video');
	muxer.endTrack('audio');
	muxer.endTrack('video'); // Idempotent even when nothing was ever written
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	check(parseBoxes(bytes).map(b => b.type).join(',') === 'ftyp,mfra', 'no moov/moof is synthesized for never-used tracks');
	check(parseTrafs(bytes).length === 0, 'the output contains no track runs');
});

// ---------------------------------------------------------------------------
// While both tracks stay active, the existing interleave/timing behavior is
// untouched: every fragment carries both trafs on the same time grid.
// ---------------------------------------------------------------------------

test('two active tracks keep the established interleave and timestamps', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'avc', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	for (let i = 0; i < 6; i++) {
		muxer.addVideoChunkRaw(new Uint8Array([i]), 'key', i * SAMPLE_US, SAMPLE_US, AVC_CONFIG);
		muxer.addAudioChunkRaw(new Uint8Array([i]), 'key', i * SAMPLE_US, SAMPLE_US);
	}
	muxer.endTrack('video');
	muxer.endTrack('audio');
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	const moofs = parseMoofs(bytes);
	for (let i = 0; i < moofs.length; i++) {
		check(moofs[i].trafs.map(t => t.trackId).sort((a, b) => a - b).join(',') === '1,2',
			`fragment ${i} still interleaves both active tracks`);
	}

	const videoTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
	const audioTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
	const videoEnd = expectContiguousTrack(videoTrafs, VIDEO_STEP, 6, 'video');
	const audioEnd = expectContiguousTrack(audioTrafs, AUDIO_STEP, 6, 'audio');
	check(videoEnd === 6 * VIDEO_STEP, 'video decode and presentation timing is untouched');
	check(audioEnd === 6 * AUDIO_STEP, 'audio decode and presentation timing is untouched');
});

// ---------------------------------------------------------------------------
// Ending one track must also commit samples of the surviving track that were
// still queued waiting for an interleaving point. Otherwise the surviving
// track's later, short-circuited additions could jump ahead of its queued
// samples and corrupt decode order. A short fragment duration puts each held
// sample in its own moof so a reordering surfaces as a non-contiguous tfdt.
// ---------------------------------------------------------------------------

test('ending a track commits the surviving track queued samples in decode order', () => {
	// Audio survives: audio samples ahead of the last video frame are queued when video ends.
	{
		const target = new ArrayBufferTarget();
		const muxer = new Muxer({
			target,
			fastStart: 'fragmented',
			minFragmentDuration: 0.1,
			video: { codec: 'avc', width: 16, height: 16 },
			audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
		});
		muxer.addVideoChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US, AVC_CONFIG);
		muxer.addAudioChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US);
		muxer.addAudioChunkRaw(new Uint8Array([1]), 'key', SAMPLE_US, SAMPLE_US);   // queued: beyond last video dts
		muxer.addAudioChunkRaw(new Uint8Array([2]), 'key', 2 * SAMPLE_US, SAMPLE_US); // still queued
		muxer.endTrack('video');
		muxer.addAudioChunkRaw(new Uint8Array([3]), 'key', 3 * SAMPLE_US, SAMPLE_US); // added after the ending
		muxer.finalize();

		const moofs = parseMoofs(new Uint8Array(target.buffer));
		const audioTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
		const audioEnd = expectContiguousTrack(audioTrafs, AUDIO_STEP, 4, 'surviving audio');
		check(audioEnd === 4 * AUDIO_STEP, 'all four audio samples stay ordered after video ended');
		const videoTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
		check(videoTrafs.length === 1 && videoTrafs[0].baseDecodeTime === 0, 'the ended video track keeps its single fragment');
	}

	// Video survives: the symmetric queue on the video side.
	{
		const target = new ArrayBufferTarget();
		const muxer = new Muxer({
			target,
			fastStart: 'fragmented',
			minFragmentDuration: 0.1,
			video: { codec: 'avc', width: 16, height: 16 },
			audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
		});
		muxer.addVideoChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US, AVC_CONFIG);
		muxer.addAudioChunkRaw(new Uint8Array([0]), 'key', 0, SAMPLE_US);
		muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', SAMPLE_US, SAMPLE_US, AVC_CONFIG);   // queued
		muxer.addVideoChunkRaw(new Uint8Array([2]), 'key', 2 * SAMPLE_US, SAMPLE_US, AVC_CONFIG); // still queued
		muxer.endTrack('audio');
		muxer.addVideoChunkRaw(new Uint8Array([3]), 'key', 3 * SAMPLE_US, SAMPLE_US, AVC_CONFIG); // added after the ending
		muxer.finalize();

		const moofs = parseMoofs(new Uint8Array(target.buffer));
		const videoTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 1);
		const videoEnd = expectContiguousTrack(videoTrafs, VIDEO_STEP, 4, 'surviving video');
		check(videoEnd === 4 * VIDEO_STEP, 'all four video frames stay ordered after audio ended');
		const audioTrafs = moofs.flatMap(moof => moof.trafs).filter(t => t.trackId === 2);
		check(audioTrafs.length === 1 && audioTrafs[0].baseDecodeTime === 0, 'the ended audio track keeps its single fragment');
	}
});
