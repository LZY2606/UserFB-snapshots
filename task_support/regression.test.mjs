import { test } from 'node:test';
import { Muxer, ArrayBufferTarget, StreamTarget } from '../src/index.ts';
import { check } from './taskcheck.mjs';

// ---------------------------------------------------------------------------
// Minimal ISO-BMFF parser: enough to walk boxes and inspect moov/moof traffic.
// ---------------------------------------------------------------------------

const CONTAINER_BOXES = new Set([
	'moov', 'moof', 'traf', 'mvex', 'trak', 'mdia', 'minf', 'stbl', 'dinf', 'edts', 'udta'
]);

const typeAt = (bytes, at) => String.fromCharCode(...bytes.subarray(at + 4, at + 8));

function* boxes(bytes, dv, at, end) {
	while (at + 8 <= end) {
		let size = dv.getUint32(at);
		const type = typeAt(bytes, at);
		let headerSize = 8;
		if (size === 1) { // 64-bit largesize
			size = Number(dv.getBigUint64(at + 8));
			headerSize = 16;
		} else if (size === 0) { // box extends to end of file
			size = end - at;
		}
		if (size < 8 || at + size > end) break;
		yield { type, start: at, contentStart: at + headerSize, end: at + size };
		at += size;
	}
}

function findBoxes(bytes, dv, at, end, name, out = []) {
	for (const box of boxes(bytes, dv, at, end)) {
		if (box.type === name) out.push(box);
		if (CONTAINER_BOXES.has(box.type)) findBoxes(bytes, dv, box.contentStart, box.end, name, out);
	}
	return out;
}

const assemble = (writes) => {
	const length = Math.max(0, ...writes.map(w => w.position + w.data.length));
	const all = new Uint8Array(length);
	for (const w of writes) all.set(w.data, w.position);
	return all;
};

// Track IDs advertised in the initial moov box (one trak per configured, sampled track).
function moovTrackIds(bytes) {
	const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const moov = findBoxes(bytes, dv, 0, bytes.length, 'moov')[0];
	check(!!moov, 'moov box present');
	const ids = [];
	for (const trak of findBoxes(bytes, dv, moov.contentStart, moov.end, 'trak')) {
		const tkhd = findBoxes(bytes, dv, trak.contentStart, trak.end, 'tkhd')[0];
		const version = dv.getUint8(tkhd.contentStart);
		// contentStart points at the version byte: v0 -> creation(4)+modification(4), v1 -> two u64s
		const idOffset = version === 1 ? 20 : 12;
		ids.push(dv.getUint32(tkhd.contentStart + idOffset));
	}
	return ids;
}

// Parses every movie fragment into { sequence, tracks: [{ trackId, dts, sampleCount, durations }] }.
function parseFragments(bytes) {
	const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const result = [];

	for (const moof of findBoxes(bytes, dv, 0, bytes.length, 'moof')) {
		const mfhd = findBoxes(bytes, dv, moof.contentStart, moof.end, 'mfhd')[0];
		const sequence = dv.getUint32(mfhd.contentStart + 4);
		const tracks = [];

		for (const traf of findBoxes(bytes, dv, moof.contentStart, moof.end, 'traf')) {
			const tfhd = findBoxes(bytes, dv, traf.contentStart, traf.end, 'tfhd')[0];
			const tfhdFlags = dv.getUint32(tfhd.contentStart) & 0xffffff;
			let p = tfhd.contentStart + 4; // past version/flags
			const trackId = dv.getUint32(p); p += 4;
			let defaultDuration = null;
			if (tfhdFlags & 0x00008) { defaultDuration = dv.getUint32(p); p += 4; }
			if (tfhdFlags & 0x00010) p += 4; // default sample size
			if (tfhdFlags & 0x00020) p += 4; // default sample flags

			const tfdt = findBoxes(bytes, dv, traf.contentStart, traf.end, 'tfdt')[0];
			const tfdtVersion = dv.getUint8(tfdt.contentStart);
			const dts = tfdtVersion === 1
				? Number(dv.getBigUint64(tfdt.contentStart + 4))
				: dv.getUint32(tfdt.contentStart + 4);

			const trun = findBoxes(bytes, dv, traf.contentStart, traf.end, 'trun')[0];
			const trunFlags = dv.getUint32(trun.contentStart) & 0xffffff;
			let q = trun.contentStart + 4; // past version/flags
			const sampleCount = dv.getUint32(q); q += 4;
			if (trunFlags & 0x0001) q += 4; // data offset
			if (trunFlags & 0x0004) q += 4; // first sample flags

			const durations = [];
			for (let i = 0; i < sampleCount; i++) {
				const duration = (trunFlags & 0x0100) ? dv.getUint32(q) : defaultDuration;
				if (trunFlags & 0x0100) q += 4; // sample duration
				if (trunFlags & 0x0200) q += 4; // sample size
				if (trunFlags & 0x0400) q += 4; // sample flags
				if (trunFlags & 0x0800) q += 4; // sample composition time offset
				durations.push(duration);
			}

			tracks.push({ trackId, dts, sampleCount, durations });
		}

		result.push({ sequence, tracks });
	}

	return result;
}

const countMoofs = (bytes) => parseFragments(bytes).length;

const VIDEO_TIMESCALE = 57600;
const AUDIO_TIMESCALE = 48000;
const VIDEO_ID = 1;
const AUDIO_ID = 2;

test('ended video lets active audio publish fragments before finalize, later moofs carry audio only', () => {
	const writes = [];
	const target = new StreamTarget({ onData: (data, position) => writes.push({ data: new Uint8Array(data), position }) });
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	// One video frame and one audio frame, each 100 ms long, starting at zero.
	muxer.addVideoChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, 100000);
	muxer.addAudioChunkRaw(new Uint8Array([1]), 'key', 0, 100000);
	muxer.endTrack('video');
	muxer.endTrack('video'); // repeated call must be a safe no-op

	const moofsAtEnd = countMoofs(assemble(writes));
	check(moofsAtEnd >= 1, 'ending the video flushed a fragment before further audio arrived');

	// Keep the surviving audio track fed; it must trigger real-time fragments on its own.
	for (let i = 1; i <= 8; i++) {
		muxer.addAudioChunkRaw(new Uint8Array([i + 1]), 'key', i * 100000, 100000);
	}

	const beforeFinalize = assemble(writes);
	const fragmentsBeforeFinalize = parseFragments(beforeFinalize);
	check(fragmentsBeforeFinalize.length > moofsAtEnd,
		'active audio published additional fragments before overall finalize');

	// First fragment holds both tracks; every subsequent fragment holds audio only.
	for (const fragment of fragmentsBeforeFinalize) {
		const ids = fragment.tracks.map(t => t.trackId);
		if (fragment.sequence === 1) {
			check(ids.includes(VIDEO_ID) && ids.includes(AUDIO_ID),
				'first fragment interleaves both tracks');
		} else {
			check(ids.length === 1 && ids[0] === AUDIO_ID,
				`fragment ${fragment.sequence} after video end carries audio only`);
		}
	}

	// The video track closed on its single, last sample: it never appears again and keeps its duration.
	const videoTraffics = fragmentsBeforeFinalize.flatMap(f => f.tracks).filter(t => t.trackId === VIDEO_ID);
	check(videoTraffics.length === 1, 'video appears in exactly one fragment (no dummy frames generated)');
	check(videoTraffics[0].sampleCount === 1, 'ended video kept only its real sample');
	check(videoTraffics[0].durations[0] === VIDEO_TIMESCALE / 10,
		'ended video duration equals its last declared sample duration');

	// Surviving audio: continuous decode times and per-sample durations across every moof already published.
	const audioRuns = fragmentsBeforeFinalize.flatMap(f => f.tracks).filter(t => t.trackId === AUDIO_ID);
	let expectedDts = 0;
	let flushedAudioSamples = 0;
	for (const run of audioRuns) {
		check(run.dts === expectedDts, `audio fragment base decode time is continuous (got ${run.dts}, want ${expectedDts})`);
		for (const duration of run.durations) {
			check(duration === AUDIO_TIMESCALE / 10, 'audio sample duration is preserved (4800 units)');
			expectedDts += duration;
			flushedAudioSamples++;
		}
	}
	// Eight of the nine audio samples already shipped in real time; the last one stays buffered until finalize.
	check(flushedAudioSamples === 8, 'all pre-finalize audio samples are real (no silence inserted)');

	// Initial moov retains every configured track that actually carried a sample.
	check(JSON.stringify(moovTrackIds(beforeFinalize).sort()) === JSON.stringify([VIDEO_ID, AUDIO_ID]),
		'moov retains both configured, sampled tracks');

	muxer.finalize(); // seals the still-active audio track
	const finalized = assemble(writes);
	const finalFragments = parseFragments(finalized);
	check(finalFragments.length >= fragmentsBeforeFinalize.length, 'finalize keeps prior fragments and seals remainder');
	check(findTopLevelTypes(finalized).at(-1) === 'mfra', 'mfra box closes the fragmented file');

	// After finalize all nine real audio samples are present, still on one continuous timeline with no silence.
	const finalAudioRuns = finalFragments.flatMap(f => f.tracks).filter(t => t.trackId === AUDIO_ID);
	let finalDts = 0;
	let totalAudioSamples = 0;
	for (const run of finalAudioRuns) {
		check(run.dts === finalDts, `finalized audio decode time stays continuous (got ${run.dts}, want ${finalDts})`);
		for (const duration of run.durations) {
			check(duration === AUDIO_TIMESCALE / 10, 'finalized audio sample duration is preserved');
			finalDts += duration;
			totalAudioSamples++;
		}
	}
	check(totalAudioSamples === 9, 'all nine real audio samples were written, no silence or virtual frames');
	check(finalDts === 9 * (AUDIO_TIMESCALE / 10), 'audio timeline ends exactly after the last real sample duration');
});

test('interleaving and established decode/presentation times are untouched while both tracks stay active', () => {
	const writes = [];
	const target = new StreamTarget({ onData: (data, position) => writes.push({ data: new Uint8Array(data), position }) });
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100000);
	muxer.addAudioChunkRaw(new Uint8Array([2]), 'key', 0, 100000);
	// A second video keyframe one minimum-fragment-length later, released by the matching audio sample, forces a
	// normal interleaved fragment flush while both tracks are still active.
	muxer.addVideoChunkRaw(new Uint8Array([3]), 'key', 100000, 100000);
	muxer.addAudioChunkRaw(new Uint8Array([4]), 'key', 100000, 100000);

	const fragments = parseFragments(assemble(writes));
	check(fragments.length >= 1, 'a fragment was flushed while both tracks were active');
	const first = fragments[0];
	const byId = Object.fromEntries(first.tracks.map(t => [t.trackId, t]));
	check(!!byId[VIDEO_ID] && !!byId[AUDIO_ID], 'active fragment interleaves video and audio');
	check(byId[VIDEO_ID].dts === 0 && byId[AUDIO_ID].dts === 0, 'both tracks start at decode time zero');
	check(byId[VIDEO_ID].durations[0] === VIDEO_TIMESCALE / 10, 'video sample duration unchanged');
	check(byId[AUDIO_ID].durations[0] === AUDIO_TIMESCALE / 10, 'audio sample duration unchanged');

	muxer.finalize();
});

test('ended track rejects further samples, repeats safely, and non-fragmented/unknown tracks are refused', () => {
	// Repeated end and post-end rejection.
	const buffered = new ArrayBufferTarget();
	const muxer = new Muxer({
		target: buffered,
		fastStart: 'fragmented',
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});
	muxer.addAudioChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, 21333);
	muxer.endTrack('audio');
	let repeatThrew = false;
	try { muxer.endTrack('audio'); } catch { repeatThrew = true; }
	check(!repeatThrew, 'repeated endTrack on an ended track is a safe no-op');

	let sampleThrew = false;
	try { muxer.addAudioChunkRaw(new Uint8Array([3]), 'key', 21333, 21333); } catch { sampleThrew = true; }
	check(sampleThrew, 'adding a sample to an ended track throws before anything is written');
	muxer.finalize();

	// Non-fragmented muxers refuse the operation.
	for (const fastStart of ['in-memory', false]) {
		const plain = new Muxer({
			target: new ArrayBufferTarget(),
			fastStart,
			audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
		});
		let threw = false;
		try { plain.endTrack('audio'); } catch { threw = true; }
		check(threw, `endTrack is rejected for fastStart=${String(fastStart)}`);
	}

	// Unknown track kind (no such track configured).
	const videoLess = new Muxer({
		target: new ArrayBufferTarget(),
		fastStart: 'fragmented',
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});
	let unknownThrew = false;
	try { videoLess.endTrack('video'); } catch { unknownThrew = true; }
	check(unknownThrew, 'endTrack throws for a track that was never declared');
});

test('empty track ended before the first fragment is omitted from moov/mfra; sampled track is retained', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.endTrack('video'); // video never receives a single sample and ends before the first fragment
	muxer.addAudioChunkRaw(new Uint8Array([1, 2]), 'key', 0, 21333);
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);

	check(JSON.stringify(moovTrackIds(bytes)) === JSON.stringify([AUDIO_ID]),
		'moov omits the never-sampled video and keeps the audio track');

	const tfras = findBoxes(bytes, dv, 0, bytes.length, 'tfra');
	check(tfras.every(box => dv.getUint32(box.contentStart + 4) === AUDIO_ID),
		'mfra carries no random-access entry for the omitted empty video');
	check(findTopLevelTypes(bytes).at(-1) === 'mfra', 'file still finalizes with an mfra box');
});

test('finalize seals the surviving track after the other one ended early', () => {
	const writes = [];
	const target = new StreamTarget({ onData: (data, position) => writes.push({ data: new Uint8Array(data), position }) });
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100000);
	muxer.addAudioChunkRaw(new Uint8Array([2]), 'key', 0, 100000);
	muxer.endTrack('video');
	muxer.addAudioChunkRaw(new Uint8Array([3]), 'key', 100000, 100000); // left buffered, below fragment threshold

	const fragmentsBefore = parseFragments(assemble(writes)).length;
	muxer.finalize(); // must flush the buffered audio and append mfra
	const bytes = assemble(writes);
	const fragmentsAfter = parseFragments(bytes);

	check(fragmentsAfter.length >= fragmentsBefore, 'finalize does not drop already published fragments');
	const lastFragment = fragmentsAfter.at(-1);
	check(lastFragment.tracks.length === 1 && lastFragment.tracks[0].trackId === AUDIO_ID,
		'final fragment flushes the surviving audio track only');
	check(findTopLevelTypes(bytes).at(-1) === 'mfra', 'finalize appends the mfra box');
});

test('ending a track flushes samples of the other track that were held back for interleaving, in order', () => {
	const writes = [];
	const target = new StreamTarget({ onData: (data, position) => writes.push({ data: new Uint8Array(data), position }) });
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_TIMESCALE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100000);       // video only reaches t=0
	muxer.addAudioChunkRaw(new Uint8Array([10]), 'key', 0, 100000);      // committed
	muxer.addAudioChunkRaw(new Uint8Array([11]), 'key', 100000, 100000); // held: ahead of the video
	muxer.addAudioChunkRaw(new Uint8Array([12]), 'key', 200000, 100000); // held: ahead of the video
	muxer.endTrack('video'); // no more video can ever release the held audio
	muxer.finalize();

	const fragments = parseFragments(assemble(writes));
	const audioRuns = fragments.flatMap(f => f.tracks).filter(t => t.trackId === AUDIO_ID);

	// The held audio samples must not be stranded: their fragments form one continuous, ordered timeline.
	const baseTimes = audioRuns.map(run => run.dts);
	check(baseTimes[0] === 0, 'first audio fragment still starts at decode time zero');
	for (let i = 1; i < baseTimes.length; i++) {
		check(baseTimes[i] > baseTimes[i - 1], 'held audio fragments are emitted in strictly increasing decode order');
	}

	const totalAudio = audioRuns.reduce((sum, run) => sum + run.sampleCount, 0);
	check(totalAudio === 3, 'all three real audio samples (including the two previously held) are written');

	const totalVideo = fragments
		.flatMap(f => f.tracks).filter(t => t.trackId === VIDEO_ID)
		.reduce((sum, run) => sum + run.sampleCount, 0);
	check(totalVideo === 1, 'ended video contributes only its single real sample');
});

// Top-level box sequence (does not recurse), used to confirm the mfra trailer placement.
function findTopLevelTypes(bytes) {
	const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	return [...boxes(bytes, dv, 0, bytes.length)].map(b => b.type);
}
