// Regression tests for Muxer#endTrack (fragmented MP4 permanent track end).
// Behavior assertions go through check() from taskcheck.mjs so the runner can
// record how many assertions ran (TASK_ASSERTIONS_DONE) on normal completion.
import { test } from 'node:test';
import { check } from './taskcheck.mjs';
import { Muxer, ArrayBufferTarget, StreamTarget } from '../src/index.ts';

const VIDEO_TIMESCALE = 57600; // default video timescale used by the muxer
const AUDIO_RATE = 48000;

const collectTarget = () => {
	const writes = [];
	const target = new StreamTarget({
		onData: (data, position) => writes.push({ data: new Uint8Array(data), position })
	});
	return { target, writes };
};

const assemble = (writes) => {
	const length = Math.max(0, ...writes.map(w => w.position + w.data.length));
	const all = new Uint8Array(length);
	for (const w of writes) all.set(w.data, w.position);
	return all;
};

const CONTAINERS = new Set(['moov', 'trak', 'mdia', 'minf', 'stbl', 'moof', 'traf', 'mfra', 'mvex']);

function walkBoxes(bytes, start = 0, end = bytes.length, out = []) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	let at = start;
	while (at + 8 <= end) {
		let size = view.getUint32(at);
		const type = String.fromCharCode(...bytes.subarray(at + 4, at + 8));
		let header = 8;
		if (size === 1) {
			size = Number(view.getBigUint64(at + 8));
			header = 16;
		}
		if (size === 0) size = end - at;
		if (size < header || at + size > end) break;
		const box = { type, start: at, size, header, children: [] };
		if (CONTAINERS.has(type)) walkBoxes(bytes, at + header, at + size, box.children);
		out.push(box);
		at += size;
	}
	return out;
}

function parseTraf(bytes, traf) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	let trackId = null;
	let baseMediaDecodeTime = null;
	let defaultDuration = 0;
	let sampleCount = 0;
	let durations = null;

	for (const box of traf.children) {
		const c = box.start + box.header;
		if (box.type === 'tfhd') {
			const flags = view.getUint32(c) & 0xffffff;
			let at = c + 4;
			trackId = view.getUint32(at); at += 4;
			if (flags & 0x000001) at += 8; // base data offset
			if (flags & 0x000002) at += 4; // sample description index
			if (flags & 0x000008) { defaultDuration = view.getUint32(at); at += 4; }
		} else if (box.type === 'tfdt') {
			const version = bytes[c];
			baseMediaDecodeTime = version === 1
				? Number(view.getBigUint64(c + 4))
				: view.getUint32(c + 4);
		} else if (box.type === 'trun') {
			const flags = view.getUint32(c) & 0xffffff;
			let at = c + 4;
			sampleCount = view.getUint32(at); at += 4;
			if (flags & 0x000001) at += 4; // data offset
			if (flags & 0x000004) at += 4; // first sample flags
			const hasDuration = flags & 0x000100;
			const hasSize = flags & 0x000200;
			const hasFlags = flags & 0x000400;
			const hasCto = flags & 0x000800;
			if (hasDuration) durations = [];
			for (let i = 0; i < sampleCount; i++) {
				if (hasDuration) { durations.push(view.getUint32(at)); at += 4; }
				if (hasSize) at += 4;
				if (hasFlags) at += 4;
				if (hasCto) at += 4;
			}
		}
	}

	return {
		trackId,
		baseMediaDecodeTime,
		sampleCount,
		sampleDurations: durations ?? Array(sampleCount).fill(defaultDuration)
	};
}

function parseMoof(bytes, moof) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const parsed = { sequenceNumber: null, tracks: [] };
	for (const child of moof.children) {
		if (child.type === 'mfhd') {
			parsed.sequenceNumber = view.getUint32(child.start + child.header + 4);
		} else if (child.type === 'traf') {
			parsed.tracks.push(parseTraf(bytes, child));
		}
	}
	return parsed;
}

function tkhdTrackId(bytes, tkhd) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const c = tkhd.start + tkhd.header;
	const version = bytes[c];
	return version === 1 ? view.getUint32(c + 20) : view.getUint32(c + 12);
}

const throws = (fn) => {
	try {
		fn();
		return false;
	} catch {
		return true;
	}
};

test('ended video track seals at its last sample while audio keeps publishing fragments', () => {
	const { target, writes } = collectTarget();
	// 0.05 s minimum fragment duration: each 100 ms audio sample clears the threshold even
	// with floating-point subtraction, so every sample drives its own live fragment
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.05,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_RATE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, 100_000);
	muxer.addAudioChunkRaw(new Uint8Array([9]), 'key', 0, 100_000);
	// The last video sample declares a longer duration; the track tail must use it as-is
	muxer.addVideoChunkRaw(new Uint8Array([4, 5]), 'key', 100_000, 200_000);

	muxer.endTrack('video');
	muxer.endTrack('video'); // Repeated end must be a safe no-op

	check(throws(() => muxer.addVideoChunkRaw(new Uint8Array([6]), 'key', 300_000, 100_000)),
		'ended video track accepted another sample');

	const moofsAfterEnd = walkBoxes(assemble(writes)).filter(b => b.type === 'moof');
	check(moofsAfterEnd.length === 1,
		`expected the ended track's tail fragment to be flushed, got ${moofsAfterEnd.length} moofs`);

	// Audio is still active and must drive real-time fragment output on its own
	for (let i = 1; i <= 4; i++) {
		muxer.addAudioChunkRaw(new Uint8Array([i]), 'key', i * 100_000, 100_000);
	}

	const beforeFinalize = walkBoxes(assemble(writes));
	const moofsBeforeFinalize = beforeFinalize.filter(b => b.type === 'moof');
	check(moofsBeforeFinalize.length > moofsAfterEnd.length,
		'active audio track did not publish new fragments before finalize');
	check(beforeFinalize.every(b => b.type !== 'mfra'),
		'mfra was written before finalize');

	const bytes = assemble(writes);
	const reparsed = moofsBeforeFinalize.map(m => parseMoof(bytes, m));

	// Fragment sequence numbers are consecutive
	check(reparsed.every((m, i) => m.sequenceNumber === i + 1),
		`non-consecutive fragment sequence numbers: ${reparsed.map(m => m.sequenceNumber)}`);

	// The first fragment still carries both tracks (interleaving untouched while both were active)
	check(reparsed[0].tracks.length === 2,
		`first fragment should contain both tracks, got ${reparsed[0].tracks.length}`);
	const firstVideo = reparsed[0].tracks.find(t => t.trackId === 1);
	const firstAudio = reparsed[0].tracks.find(t => t.trackId === 2);
	check(!!firstVideo && !!firstAudio, 'first fragment is missing a track');
	check(firstVideo.baseMediaDecodeTime === 0 && firstAudio.baseMediaDecodeTime === 0,
		'first fragment decode times are not zero');

	// The ended video track's tail: exactly its two real samples, the last one keeping its
	// declared 200 ms duration (11520 units at the 57600 video timescale) - no fabricated frames
	check(firstVideo.sampleCount === 2,
		`video tail fragment should hold 2 samples, got ${firstVideo.sampleCount}`);
	check(firstVideo.sampleDurations[0] === VIDEO_TIMESCALE / 10,
		`first video sample duration should be 5760, got ${firstVideo.sampleDurations[0]}`);
	check(firstVideo.sampleDurations[1] === VIDEO_TIMESCALE / 5,
		`last video sample duration should be its declared 11520, got ${firstVideo.sampleDurations[1]}`);

	// Past the end point, fragments only carry the track that still has samples
	for (const [i, moof] of reparsed.slice(1).entries()) {
		check(moof.tracks.length === 1 && moof.tracks[0].trackId === 2,
			`fragment ${i + 2} should only contain the audio track`);
		check(moof.tracks[0].baseMediaDecodeTime === (i + 1) * AUDIO_RATE / 10,
			`fragment ${i + 2} audio decode time should be ${(i + 1) * 4800}, ` +
			`got ${moof.tracks[0].baseMediaDecodeTime}`);
		check(moof.tracks[0].sampleCount === 1
			&& moof.tracks[0].sampleDurations[0] === AUDIO_RATE / 10,
			`fragment ${i + 2} audio sample duration should be 4800`);
	}

	// The original finalize seals the remaining track
	muxer.finalize();

	const finalBytes = assemble(writes);
	const topLevel = walkBoxes(finalBytes);
	check(topLevel[0]?.type === 'ftyp', 'file does not start with ftyp');
	check(topLevel.at(-1)?.type === 'mfra', 'file does not end with mfra');

	const allMoofs = topLevel.filter(b => b.type === 'moof').map(m => parseMoof(finalBytes, m));
	check(allMoofs.length === reparsed.length + 1,
		'finalize did not flush the pending audio tail fragment');
	const lastMoof = allMoofs.at(-1);
	check(lastMoof.tracks.length === 1 && lastMoof.tracks[0].trackId === 2,
		'final fragment should only contain the audio track');
	check(lastMoof.tracks[0].baseMediaDecodeTime === 4 * AUDIO_RATE / 10,
		`final audio decode time should be 19200, got ${lastMoof.tracks[0].baseMediaDecodeTime}`);

	// No silence or virtual frames were fabricated anywhere along the way
	const totalVideoSamples = allMoofs.flatMap(m => m.tracks).filter(t => t.trackId === 1)
		.reduce((n, t) => n + t.sampleCount, 0);
	const totalAudioSamples = allMoofs.flatMap(m => m.tracks).filter(t => t.trackId === 2)
		.reduce((n, t) => n + t.sampleCount, 0);
	check(totalVideoSamples === 2, `expected exactly 2 video samples, got ${totalVideoSamples}`);
	check(totalAudioSamples === 5, `expected exactly 5 audio samples, got ${totalAudioSamples}`);

	// The ended track genuinely had samples, so it stays declared in the first moov
	const moov = topLevel.find(b => b.type === 'moov');
	const trakIds = moov.children.filter(c => c.type === 'trak')
		.map(trak => tkhdTrackId(finalBytes, trak.children.find(c => c.type === 'tkhd')));
	check(trakIds.length === 2 && trakIds.includes(1) && trakIds.includes(2),
		`first moov should declare both tracks, got ${trakIds}`);
	const trexCount = moov.children.find(c => c.type === 'mvex')
		.children.filter(c => c.type === 'trex').length;
	check(trexCount === 2, `mvex should hold 2 trex boxes, got ${trexCount}`);
});

test('empty track ended before the first fragment is omitted from the moov', () => {
	const { target, writes } = collectTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.1,
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_RATE }
	});

	muxer.endTrack('audio'); // Ends before any sample and before the first fragment
	muxer.endTrack('audio'); // Safe retry

	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100_000);
	muxer.addVideoChunkRaw(new Uint8Array([2]), 'key', 100_000, 100_000);

	check(throws(() => muxer.addAudioChunkRaw(new Uint8Array([1]), 'key', 0, 100_000)),
		'ended empty audio track accepted a sample');

	muxer.finalize();

	const bytes = assemble(writes);
	const topLevel = walkBoxes(bytes);
	const moov = topLevel.find(b => b.type === 'moov');
	const traks = moov.children.filter(c => c.type === 'trak');
	check(traks.length === 1, `ended empty track should be omitted from moov, got ${traks.length} traks`);
	check(tkhdTrackId(bytes, traks[0].children.find(c => c.type === 'tkhd')) === 1,
		'remaining trak should be the video track');
	const trexCount = moov.children.find(c => c.type === 'mvex')
		.children.filter(c => c.type === 'trex').length;
	check(trexCount === 1, `mvex should hold 1 trex box, got ${trexCount}`);
	const tfraCount = topLevel.find(b => b.type === 'mfra')
		.children.filter(c => c.type === 'tfra').length;
	check(tfraCount === 1, `mfra should hold 1 tfra box, got ${tfraCount}`);

	// Every moof only references the surviving video track
	for (const moof of topLevel.filter(b => b.type === 'moof').map(m => parseMoof(bytes, m))) {
		check(moof.tracks.every(t => t.trackId === 1),
			'fragment references the omitted audio track');
	}
});

test('configured track without samples stays declared in the first moov', () => {
	const { target, writes } = collectTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: { codec: 'vp9', width: 16, height: 16 },
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_RATE }
	});

	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100_000);
	muxer.addVideoChunkRaw(new Uint8Array([2]), 'key', 100_000, 100_000);
	muxer.finalize();

	const bytes = assemble(writes);
	const moov = walkBoxes(bytes).find(b => b.type === 'moov');
	const trakCount = moov.children.filter(c => c.type === 'trak').length;
	check(trakCount === 2,
		`active but empty audio track should stay declared in the first moov, got ${trakCount} traks`);
});

test('endTrack is rejected outside fragmented mode and for undeclared tracks', () => {
	for (const fastStart of [false, 'in-memory', { expectedAudioChunks: 4 }]) {
		const muxer = new Muxer({
			target: new ArrayBufferTarget(),
			fastStart,
			audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_RATE }
		});
		check(throws(() => muxer.endTrack('audio')),
			`endTrack did not throw for fastStart=${JSON.stringify(fastStart)}`);
	}

	const audioOnly = new Muxer({
		target: new ArrayBufferTarget(),
		fastStart: 'fragmented',
		audio: { codec: 'aac', numberOfChannels: 2, sampleRate: AUDIO_RATE }
	});
	check(throws(() => audioOnly.endTrack('video')),
		'endTrack did not throw for an undeclared video track');
	check(throws(() => audioOnly.endTrack('subtitle')),
		'endTrack did not throw for an unknown track kind');

	// A single-track muxer can still end its track, retry it, and finalize normally
	audioOnly.addAudioChunkRaw(new Uint8Array([3, 5, 8]), 'key', 0, 21333);
	audioOnly.endTrack('audio');
	audioOnly.endTrack('audio');
	check(throws(() => audioOnly.addAudioChunkRaw(new Uint8Array([1]), 'key', 21333, 21333)),
		'ended audio track accepted a sample');
	audioOnly.finalize();
});
