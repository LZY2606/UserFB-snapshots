import { fileURLToPath } from 'node:url';

if (process.env.MP4_MUXER_REGRESSION_TAP !== '1') {
	// Re-run this file under an explicit TAP reporter so the harness can parse the test
	// summary, regardless of this Node version's default reporter
	const { spawnSync } = await import('node:child_process');
	const selfPath = fileURLToPath(import.meta.url);
	const hookPath = fileURLToPath(new URL('./ts-hook.mjs', import.meta.url));
	const env = { ...process.env, MP4_MUXER_REGRESSION_TAP: '1' };
	// Don't look like a nested test run, or Node will skip running the file
	delete env.NODE_TEST_CONTEXT;
	delete env.NODE_TEST_WORKER_ID;
	const result = spawnSync(
		process.execPath,
		['--import', hookPath, '--test', '--test-reporter=tap', selfPath],
		{ stdio: 'inherit', env }
	);
	process.exitCode = result.status ?? 1;
} else {
	const { test } = await import('node:test');
	const { Muxer, ArrayBufferTarget, StreamTarget } = await import('../src/index.ts');
	const { check } = await import('./taskcheck.mjs');

	runRegressionTests(test, Muxer, ArrayBufferTarget, StreamTarget, check);
}

function runRegressionTests(test, Muxer, ArrayBufferTarget, StreamTarget, check) {

// --- Minimal MP4 box parsing helpers (fragmented files only) ---

const typeAt = (bytes, at) => String.fromCharCode(bytes[at + 4], bytes[at + 5], bytes[at + 6], bytes[at + 7]);

function readBoxes(bytes, start, end) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	const boxes = [];
	let at = start;
	while (at + 8 <= end) {
		let size = view.getUint32(at);
		let headerSize = 8;
		if (size === 1) {
			size = Number(view.getBigUint64(at + 8));
			headerSize = 16;
		}
		check(size >= headerSize && at + size <= end, `malformed box at offset ${at}`);
		boxes.push({ type: typeAt(bytes, at), start: at, size, headerSize });
		at += size;
	}
	check(at === end, 'box walk did not land on a box boundary');
	return boxes;
}

const topLevelBoxes = (bytes) => readBoxes(bytes, 0, bytes.length);
const innerBoxes = (bytes, box) => readBoxes(bytes, box.start + box.headerSize, box.start + box.size);

function parseTraf(bytes, traf) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	let trackId = null;
	let decodeTime = null;
	let defaultDuration = null;
	let durations = [];

	for (const child of innerBoxes(bytes, traf)) {
		if (child.type === 'tfhd') {
			const flags = view.getUint32(child.start + 8) & 0xffffff;
			let at = child.start + 12;
			trackId = view.getUint32(at); at += 4;
			if (flags & 0x000001) at += 8; // base data offset
			if (flags & 0x000002) at += 4; // sample description index
			if (flags & 0x000008) { defaultDuration = view.getUint32(at); at += 4; }
			if (flags & 0x000010) at += 4; // default sample size
			if (flags & 0x000020) at += 4; // default sample flags
		} else if (child.type === 'tfdt') {
			const version = bytes[child.start + 8];
			decodeTime = version === 1
				? Number(view.getBigUint64(child.start + 12))
				: view.getUint32(child.start + 12);
		} else if (child.type === 'trun') {
			const flags = view.getUint32(child.start + 8) & 0xffffff;
			const sampleCount = view.getUint32(child.start + 12);
			let at = child.start + 16;
			if (flags & 0x000001) at += 4; // data offset
			if (flags & 0x000004) at += 4; // first sample flags
			durations = [];
			for (let i = 0; i < sampleCount; i++) {
				if (flags & 0x000100) { durations.push(view.getUint32(at)); at += 4; }
				else durations.push(defaultDuration);
				if (flags & 0x000200) at += 4; // sample size
				if (flags & 0x000400) at += 4; // sample flags
				if (flags & 0x000800) at += 4; // sample composition time offset
			}
		}
	}

	return { trackId, decodeTime, durations };
}

function parseMoof(bytes, moof) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	let sequenceNumber = null;
	const tracks = [];
	for (const child of innerBoxes(bytes, moof)) {
		if (child.type === 'mfhd') sequenceNumber = view.getUint32(child.start + 12);
		else if (child.type === 'traf') tracks.push(parseTraf(bytes, child));
	}
	return { sequenceNumber, tracks };
}

function trackIdOfTrak(bytes, trak) {
	const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
	for (const child of innerBoxes(bytes, trak)) {
		if (child.type === 'tkhd') {
			const version = bytes[child.start + 8];
			return view.getUint32(child.start + (version === 1 ? 28 : 20));
		}
	}
	return null;
}

const throwsSync = (fn) => {
	try {
		fn();
	} catch {
		return true;
	}
	return false;
};

const AUDIO_OPTIONS = { codec: 'aac', numberOfChannels: 2, sampleRate: 48000 };
const VIDEO_OPTIONS = { codec: 'vp9', width: 16, height: 16 };

test('ended video track lets the active audio track publish fragments on its own', () => {
	const writes = [];
	const target = new StreamTarget({
		onData: (data, position) => writes.push({ data: new Uint8Array(data), position })
	});
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		minFragmentDuration: 0.25,
		video: VIDEO_OPTIONS,
		audio: AUDIO_OPTIONS
	});

	const assemble = () => {
		const length = Math.max(0, ...writes.map(w => w.position + w.data.length));
		const all = new Uint8Array(length);
		for (const w of writes) all.set(w.data, w.position);
		return all;
	};
	const writtenMoofs = () => topLevelBoxes(assemble()).filter(b => b.type === 'moof');

	// 250 ms samples on both tracks; video stops after 750 ms while audio keeps going
	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 250000);
	muxer.addAudioChunkRaw(new Uint8Array([1]), 'key', 0, 250000);
	muxer.addVideoChunkRaw(new Uint8Array([2]), 'key', 250000, 250000);
	muxer.addAudioChunkRaw(new Uint8Array([2]), 'key', 250000, 250000);
	muxer.addVideoChunkRaw(new Uint8Array([3]), 'key', 500000, 250000);

	muxer.endTrack('video');
	muxer.endTrack('video'); // Repeating the end is a safe no-op

	check(
		throwsSync(() => muxer.addVideoChunkRaw(new Uint8Array([9]), 'key', 750000, 250000)),
		'adding a sample to an ended track must throw'
	);

	const moofsAtVideoEnd = writtenMoofs().length;
	check(moofsAtVideoEnd >= 1, 'expected at least one fragment while both tracks were active');

	for (let i = 2; i <= 8; i++) {
		muxer.addAudioChunkRaw(new Uint8Array([i]), 'key', i * 250000, 250000);
	}

	// The still-active audio track must have published new fragments in real time, before finalize()
	const moofBoxes = writtenMoofs();
	check(
		moofBoxes.length > moofsAtVideoEnd,
		'active audio track did not publish new fragments before finalize'
	);

	const bytes = assemble();
	const fragments = moofBoxes.map(b => parseMoof(bytes, b));

	fragments.forEach((fragment, i) => {
		check(fragment.sequenceNumber === i + 1, `fragment #${i + 1} has an unexpected sequence number`);
	});

	// While both tracks were active, fragments record both tracks
	check(
		fragments[0].tracks.map(t => t.trackId).join(',') === '1,2',
		'first fragment does not record both tracks'
	);
	check(
		fragments[1].tracks.map(t => t.trackId).join(',') === '1,2',
		'fragment draining the ended track does not record both tracks'
	);

	// Past the video end point, fragments only record the track that still has samples
	for (const fragment of fragments.slice(2)) {
		check(
			fragment.tracks.length === 1 && fragment.tracks[0].trackId === 2,
			'fragment past the video end point still records the ended video track'
		);
	}

	// Decode times and sample durations, in each track's timescale (video: 57600, audio: 48000)
	const videoTrafs = fragments.flatMap(f => f.tracks.filter(t => t.trackId === 1));
	const audioTrafs = fragments.flatMap(f => f.tracks.filter(t => t.trackId === 2));
	check(
		videoTrafs.map(t => t.decodeTime).join(',') === '0,14400',
		'unexpected video decode times across fragments'
	);
	check(
		audioTrafs.every((t, i) => t.decodeTime === i * 12000),
		'audio decode times are not contiguous after the video track ended'
	);
	check(
		videoTrafs.every(t => t.durations.length > 0 && t.durations.every(d => d === 14400)),
		'unexpected video sample durations'
	);
	check(
		audioTrafs.every(t => t.durations.length === 1 && t.durations[0] === 12000),
		'unexpected audio sample durations'
	);

	muxer.finalize();

	// finalize() seals the remaining track: the pending audio sample lands in one last fragment,
	// and the file is closed off with the mfra box
	const finalBoxes = topLevelBoxes(assemble());
	check(
		finalBoxes.filter(b => b.type === 'moof').length === fragments.length + 1,
		'finalize did not seal the remaining track into a final fragment'
	);
	check(finalBoxes.at(-1).type === 'mfra', 'fragmented file does not end with an mfra box');
});

test('empty track ended before the first fragment is omitted from the moov', () => {
	const target = new ArrayBufferTarget();
	const muxer = new Muxer({
		target,
		fastStart: 'fragmented',
		video: VIDEO_OPTIONS,
		audio: AUDIO_OPTIONS
	});

	muxer.endTrack('audio'); // Ends before any audio sample arrived
	muxer.addVideoChunkRaw(new Uint8Array([1]), 'key', 0, 100000);
	muxer.finalize();

	const bytes = new Uint8Array(target.buffer);
	const moovBox = topLevelBoxes(bytes).find(b => b.type === 'moov');
	check(!!moovBox, 'no moov box was written');

	const traks = innerBoxes(bytes, moovBox).filter(b => b.type === 'trak');
	check(
		traks.length === 1 && trackIdOfTrak(bytes, traks[0]) === 1,
		'empty track ended before the first fragment was not omitted from the moov'
	);

	const mvex = innerBoxes(bytes, moovBox).find(b => b.type === 'mvex');
	check(
		mvex && innerBoxes(bytes, mvex).filter(b => b.type === 'trex').length === 1,
		'mvex does not match the single surviving track'
	);
});

test('endTrack is rejected for unknown tracks and non-fragmented modes', () => {
	const inMemory = new Muxer({
		target: new ArrayBufferTarget(),
		fastStart: 'in-memory',
		audio: AUDIO_OPTIONS
	});
	check(throwsSync(() => inMemory.endTrack('audio')), 'endTrack must throw outside fragmented mode');

	const noFastStart = new Muxer({
		target: new ArrayBufferTarget(),
		fastStart: false,
		video: VIDEO_OPTIONS
	});
	check(throwsSync(() => noFastStart.endTrack('video')), 'endTrack must throw when fastStart is false');

	const audioOnlyTarget = new ArrayBufferTarget();
	const audioOnly = new Muxer({
		target: audioOnlyTarget,
		fastStart: 'fragmented',
		audio: AUDIO_OPTIONS
	});
	check(throwsSync(() => audioOnly.endTrack('video')), 'endTrack must throw for an undeclared track');
	check(throwsSync(() => audioOnly.endTrack('subtitle')), 'endTrack must throw for an unknown track kind');

	audioOnly.addAudioChunkRaw(new Uint8Array([1, 2, 3]), 'key', 0, 21333);
	audioOnly.endTrack('audio');
	audioOnly.endTrack('audio'); // Safe retry, no side effects
	check(
		throwsSync(() => audioOnly.addAudioChunkRaw(new Uint8Array([4]), 'key', 21333, 21333)),
		'ended track accepted another sample'
	);

	// The original finalize() still seals the ended track's pending samples
	audioOnly.finalize();
	const names = topLevelBoxes(new Uint8Array(audioOnlyTarget.buffer)).map(b => b.type);
	check(
		names.join(',') === 'ftyp,moov,moof,mdat,mfra',
		'finalize did not seal the ended track into a complete fragmented file'
	);
});
}
