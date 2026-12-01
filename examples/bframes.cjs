'use strict';
// Standalone demo for the decodeBFrames option of JSMpeg.Decoder.MPEG1Video.
// It loads the unmodified library sources from src/, decodes the bundled
// 48x32 MPEG-1 elementary stream that contains B-pictures and checks the
// 12 delivered pictures against the independently decoded display-order
// reference (fixtures/bframes.yuv). No browser, npm package or external
// decoder is required.
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');

const root = path.join(__dirname, '..');

function loadJSMpeg() {
	const context = vm.createContext({
		console,
		Uint8Array, Uint8ClampedArray, Uint32Array, Int32Array, Int16Array,
		ArrayBuffer, Math, Date
	});
	context.JSMpeg = {
		Decoder: {},
		Now: () => 0,
		Fill: (array, value) => array.fill(value)
	};
	for (const file of ['buffer.js', 'decoder.js', 'mpeg1.js']) {
		vm.runInContext(
			fs.readFileSync(path.join(root, 'src', file), 'utf8'),
			context,
			{filename: file}
		);
	}
	return context.JSMpeg;
}

const JSMpeg = loadJSMpeg();
const stream = fs.readFileSync(path.join(root, 'fixtures', 'bframes.m1v'));
// Raw yuv420p, display order: one Y (48*32) then Cb and Cr (24*16) per frame.
const reference = fs.readFileSync(path.join(root, 'fixtures', 'bframes.yuv'));

const WIDTH = 48;
const HEIGHT = 32;
const FRAME_RATE = 25;
const FRAME_BYTES = WIDTH * HEIGHT * 3 / 2;
const FRAME_COUNT = 12;

let rendered = 0;
let callbacks = 0;
let maxError = 0;
let totalError = 0;
let sampleCount = 0;

const decoder = new JSMpeg.Decoder.MPEG1Video({
	decodeFirstFrame: false,
	decodeBFrames: true,
	onVideoDecode: () => {
		callbacks++;
	}
});

decoder.connect({
	resize: (w, h) => {
		assert.equal(w, WIDTH);
		assert.equal(h, HEIGHT);
	},
	render: (y, cr, cb) => {
		const planes = [y, cb, cr];
		let offset = rendered * FRAME_BYTES;
		for (const plane of planes) {
			for (const pixel of plane) {
				const error = Math.abs(pixel - reference[offset++]);
				maxError = Math.max(maxError, error);
				totalError += error;
				sampleCount++;
			}
		}
		rendered++;
	}
});

// One write() call with the complete material, as required for offline use.
decoder.write(0, stream);
decoder.finish();

let successful = 0;
while (decoder.decode()) {
	successful++;
	assert.equal(rendered, successful);
	assert.equal(callbacks, successful);
	assert.ok(Math.abs(decoder.currentTime - successful / FRAME_RATE) < 1e-9);
}

assert.equal(successful, FRAME_COUNT);
assert.equal(rendered, FRAME_COUNT);
assert.equal(callbacks, FRAME_COUNT);
assert.equal(decoder.currentFrame, FRAME_COUNT);
assert.ok(maxError <= 4, `max pixel error ${maxError} exceeds 4`);
assert.ok(
	totalError / sampleCount <= 1,
	`mean pixel error ${totalError / sampleCount} exceeds 1`
);

// After draining, finish()/decode() must not publish anything again.
decoder.finish();
assert.equal(decoder.decode(), false);
assert.equal(rendered, FRAME_COUNT);
assert.ok(
	Math.abs(decoder.currentTime - FRAME_COUNT / FRAME_RATE) < 1e-9,
	`currentTime ${decoder.currentTime}`
);

console.log(
	`frames=${rendered} max_error=${maxError} ` +
	`mean_error=${(totalError / sampleCount).toFixed(4)}`
);
console.log('BFRAMES_DEMO_OK');
