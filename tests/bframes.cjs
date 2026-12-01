'use strict';
// Tests for the decodeBFrames option of JSMpeg.Decoder.MPEG1Video.
//
// Everything here is plain JavaScript using only Node's standard library.
// The synthetic MPEG-1 elementary streams are constructed by the small
// encoder at the bottom of this file, and the expected pixels are computed
// by an independent reference model (flat intra fills plus the MPEG-1
// half-pel interpolation / bidirectional averaging formulas). Production
// decoder output is never used as an expectation.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const crypto = require('node:crypto');

const load = require(path.join(__dirname, '..', 'task_support', 'load.cjs'));
const M = load().Decoder.MPEG1Video;

const FIXTURES = path.join(__dirname, '..', 'fixtures');
const FRAME_RATE = 25;

// ---------------------------------------------------------------------------
// Bit writer
// ---------------------------------------------------------------------------

class BitWriter {
	constructor() {
		this.bytes = [];
		this.current = 0;
		this.bits = 0;
	}

	writeBit(bit) {
		this.current = (this.current << 1) | (bit & 1);
		this.bits++;
		if (this.bits === 8) {
			this.bytes.push(this.current);
			this.current = 0;
			this.bits = 0;
		}
	}

	write(value, count) {
		for (let i = count - 1; i >= 0; i--) {
			this.writeBit((value >> i) & 1);
		}
	}

	writeString(bits) {
		for (const bit of bits) {
			this.writeBit(bit === '1' ? 1 : 0);
		}
	}

	align() {
		while (this.bits !== 0) {
			this.writeBit(0);
		}
	}

	startCode(code) {
		this.align();
		this.write(0x00000100 | code, 32);
	}

	toUint8Array() {
		this.align();
		const out = new Uint8Array(this.bytes.length);
		out.set(this.bytes);
		return out;
	}
}

// ---------------------------------------------------------------------------
// VLC inverse tables, derived from the decoder's own trie tables
// ---------------------------------------------------------------------------

function inverseVlc(table) {
	const map = new Map();
	(function walk(state, prefix) {
		for (const bit of [0, 1]) {
			const next = table[state + bit];
			if (next < 0) {
				continue;
			}
			if (table[next] === 0) {
				map.set(table[next + 2], prefix + bit);
			}
			else {
				walk(next, prefix + bit);
			}
		}
	})(0, '');
	return map;
}

const ADDR_VLC = inverseVlc(M.MACROBLOCK_ADDRESS_INCREMENT);
const MOTION_VLC = inverseVlc(M.MOTION);
const CBP_VLC = inverseVlc(M.CODE_BLOCK_PATTERN);
const DC_LUMA_VLC = inverseVlc(M.DCT_DC_SIZE_LUMINANCE);
const DC_CHROMA_VLC = inverseVlc(M.DCT_DC_SIZE_CHROMINANCE);
const DCT_VLC = inverseVlc(M.DCT_COEFF);
const TYPE_VLC = {
	1: inverseVlc(M.MACROBLOCK_TYPE_INTRA),
	2: inverseVlc(M.MACROBLOCK_TYPE_PREDICTIVE),
	3: inverseVlc(M.MACROBLOCK_TYPE_B)
};

// ---------------------------------------------------------------------------
// MPEG-1 elementary stream builder
// ---------------------------------------------------------------------------

const PIC_I = M.PICTURE_TYPE.INTRA;
const PIC_P = M.PICTURE_TYPE.PREDICTIVE;
const PIC_B = M.PICTURE_TYPE.B;
const START_GROUP = 0xb8; // group_of_pictures start code

class StreamBuilder {
	constructor(width, height) {
		this.w = new BitWriter();
		this.width = width;
		this.mbWidth = width >> 4;
		this.mbHeight = height >> 4;

		this.w.startCode(M.START.SEQUENCE);
		this.w.write(width, 12);
		this.w.write(height, 12);
		this.w.write(1, 4); // pixel aspect ratio
		this.w.write(3, 4); // 25 fps
		this.w.write(0x3ffff, 18); // bitrate
		this.w.write(1, 1); // marker
		this.w.write(0x100, 10); // vbv buffer size
		this.w.write(0, 1); // constrained
		this.w.write(0, 1); // no custom intra matrix
		this.w.write(0, 1); // no custom non-intra matrix

		this.w.startCode(START_GROUP);
		// 25-bit time code (filled with ones here as its content is never
		// parsed by the decoder; ones also avoid emulated start codes),
		// then closed_gop=1 and broken_link=0.
		this.w.write(0x1ffffff, 25);
		this.w.write(1, 1); // closed gop
		this.w.write(0, 1); // broken link
	}

	pictureHeader(temporalReference, type, motion) {
		this.currentType = type;
		this.w.startCode(M.START.PICTURE);
		this.w.write(temporalReference & 0x3ff, 10);
		this.w.write(type, 3);
		this.w.write(0xffff, 16); // vbv delay
		if (type === PIC_P) {
			this.w.write(motion.fullPelForward ? 1 : 0, 1);
			this.w.write(motion.forwardFCode, 3);
		}
		else if (type === PIC_B) {
			this.w.write(motion.fullPelForward ? 1 : 0, 1);
			this.w.write(motion.forwardFCode, 3);
			this.w.write(motion.fullPelBackward ? 1 : 0, 1);
			this.w.write(motion.backwardFCode, 3);
		}
	}

	slice(sliceNumber, quantizerScale, macroblocks) {
		this.w.startCode(sliceNumber);
		this.w.write(quantizerScale, 5);
		this.w.write(0, 1); // extra bit

		// Every slice starts with fresh DC predictors.
		this.dcPredY = 128;
		this.dcPred4 = 128;
		this.dcPred5 = 128;

		// The decoder starts each slice one address before its first MB, so
		// the first macroblock_address_increment is 1.
		let address = (sliceNumber - 1) * this.mbWidth - 1;
		for (const mb of macroblocks) {
			const increment = mb.address - address;
			assert.ok(increment >= 1, 'macroblock addresses must increase');
			this.w.writeString(ADDR_VLC.get(increment));
			address = mb.address;

			if (mb.skipped) {
				// A skipped macroblock contributes only its address; the
				// decoder reconstructs it from the active predictors.
				continue;
			}

			// The macroblock type VLC table is selected by the picture the
			// slice belongs to (an intra MB inside a B uses the B-table).
			this.w.writeString(TYPE_VLC[this.currentType].get(mb.macroblockType));
			if (mb.macroblockType & 0x10) {
				this.w.write(mb.quantizerScale, 5);
			}

			const intra = (mb.macroblockType & 0x01) !== 0;
			if (intra) {
				this.writeIntraBlocks(mb);
				continue;
			}

			if (mb.macroblockType & 0x08) {
				this.writeMotion(mb.forward, mb.fCodeForward, mb.fullPelForward);
			}
			if (mb.macroblockType & 0x04) {
				this.writeMotion(mb.backward, mb.fCodeBackward, mb.fullPelBackward);
			}

			if (mb.macroblockType & 0x02) {
				const cbp = mb.cbp;
				this.w.writeString(CBP_VLC.get(cbp));
				for (let block = 0, mask = 0x20; block < 6; block++, mask >>= 1) {
					if (cbp & mask) {
						this.writeInterBlock(mb.levels[block]);
					}
				}
			}
		}
		this.w.align();
	}

	writeIntraBlocks(mb) {
		// Intra DC predictors persist across macroblocks and are reset at
		// the start of every slice (see slice()). The decoder maps block 4
		// onto the Cb plane and block 5 onto the Cr plane, so the flat array
		// is ordered [Y x4, Cb, Cr].
		for (let block = 0; block < 6; block++) {
			const value = mb.flat[block];
			const predictor = block < 4
				? this.dcPredY
				: (block === 4 ? this.dcPred4 : this.dcPred5);
			const differential = value - predictor;
			const size = differential === 0 ? 0 : bitLength(Math.abs(differential));
			this.w.writeString(
				(block < 4 ? DC_LUMA_VLC : DC_CHROMA_VLC).get(size)
			);
			if (size > 0) {
				this.w.write(signedValue(differential, size), size);
			}
			if (block < 4) {
				this.dcPredY = value;
			}
			else if (block === 4) {
				this.dcPred4 = value;
			}
			else {
				this.dcPred5 = value;
			}
			this.writeEob();
		}
	}

	writeInterBlock(level) {
		if (level === 0) {
			this.writeEob();
			return;
		}
		const key = (0 << 8) | Math.abs(level);
		if (DCT_VLC.has(key)) {
			this.w.writeString(DCT_VLC.get(key));
			this.w.write(level < 0 ? 1 : 0, 1);
		}
		else {
			// escape: run(6) + level(8)
			this.w.writeString(DCT_VLC.get(0xffff));
			this.w.write(0, 6);
			const encoded = level < 0 ? level + 256 : level;
			this.w.write(encoded, 8);
		}
		this.writeEob();
	}

	writeMotion(vector, fCode, fullPel) {
		// The decoder stores vectors in half-pel units; full-pel streams
		// carry the integer-pel code, so convert per component.
		for (const component of vector) {
			this.writeVectorComponent(fullPel ? component >> 1 : component, fCode);
		}
	}

	writeVectorComponent(delta, fCode) {
		if (delta === 0) {
			this.w.writeString(MOTION_VLC.get(0));
			return;
		}
		const rSize = fCode - 1;
		const magnitude = Math.abs(delta);
		let code;
		let r = 0;
		if (fCode === 1) {
			code = Math.sign(delta) * magnitude;
		}
		else {
			// Invert the decoder reconstruction:
			// |delta| = (|code| - 1) * 2^rSize + r + 1
			code = Math.sign(delta) * ((((magnitude - 1) >> rSize) + 1));
			r = (magnitude - 1) & ((1 << rSize) - 1);
		}
		if (MOTION_VLC.get(code) === undefined) {
			throw new Error('no motion VLC for code ' + code + ' fCode ' + fCode);
		}
		this.w.writeString(MOTION_VLC.get(code));
		if (fCode !== 1) {
			this.w.write(r, rSize);
		}
	}

	writeEob() {
		this.w.writeString(DCT_VLC.get(0x0001));
		this.w.write(0, 1);
	}

	build() {
		return this.w.toUint8Array();
	}
}

function bitLength(value) {
	let size = 0;
	while (value > 0) {
		size++;
		value >>= 1;
	}
	return size;
}

function signedValue(differential, size) {
	return differential < 0 ? differential + (1 << size) - 1 : differential;
}

// ---------------------------------------------------------------------------
// Independent reference pixel model
// ---------------------------------------------------------------------------

class Planes {
	constructor(codedWidth, codedHeight) {
		this.w = codedWidth;
		this.h = codedHeight;
		this.Y = new Uint8ClampedArray(codedWidth * codedHeight);
		this.Cr = new Uint8ClampedArray(codedWidth * codedHeight / 4);
		this.Cb = new Uint8ClampedArray(codedWidth * codedHeight / 4);
	}

	clone() {
		const p = new Planes(this.w, this.h);
		p.Y.set(this.Y);
		p.Cr.set(this.Cr);
		p.Cb.set(this.Cb);
		return p;
	}
}

function fillMacroblock(planes, mbCol, mbRow, y, cr, cb) {
	for (let row = 0; row < 16; row++) {
		for (let col = 0; col < 16; col++) {
			planes.Y[(mbRow * 16 + row) * planes.w + mbCol * 16 + col] = y;
		}
	}
	for (let row = 0; row < 8; row++) {
		for (let col = 0; col < 8; col++) {
			const index = (mbRow * 8 + row) * (planes.w >> 1) + mbCol * 8 + col;
			planes.Cr[index] = cr;
			planes.Cb[index] = cb;
		}
	}
}

function sample(src, width, base, stride, halfH, halfV) {
	if (!halfH && !halfV) {
		return src[base];
	}
	if (halfH && !halfV) {
		return (src[base] + src[base + 1] + 1) >> 1;
	}
	if (!halfH && halfV) {
		return (src[base] + src[base + stride] + 1) >> 1;
	}
	return (
		src[base] + src[base + 1] +
		src[base + stride] + src[base + stride + 1] + 2
	) >> 2;
}

// Writes one interpolated macroblock of `planes` from reference `ref`.
function predictMacroblock(planes, ref, mbCol, mbRow, motion, width, halfWidth) {
	const intH = motion[0] >> 1;
	const intV = motion[1] >> 1;
	const halfH = (motion[0] & 1) === 1;
	const halfV = (motion[1] & 1) === 1;
	const top = mbRow * 16;
	const left = mbCol * 16;

	for (let row = 0; row < 16; row++) {
		for (let col = 0; col < 16; col++) {
			const base = (top + intV + row) * width + left + intH + col;
			planes.Y[(top + row) * width + left + col] =
				sample(ref.Y, width, base, width, halfH, halfV);
		}
	}

	const cmH = motion[0] / 2;
	const cmV = motion[1] / 2;
	const cIntH = cmH >> 1;
	const cIntV = cmV >> 1;
	const cHalfH = (cmH & 1) === 1;
	const cHalfV = (cmV & 1) === 1;
	const cTop = mbRow * 8;
	const cLeft = mbCol * 8;

	for (let row = 0; row < 8; row++) {
		for (let col = 0; col < 8; col++) {
			const base = (cTop + cIntV + row) * halfWidth + cLeft + cIntH + col;
			const index = (cTop + row) * halfWidth + cLeft + col;
			planes.Cr[index] = sample(ref.Cr, halfWidth, base, halfWidth, cHalfH, cHalfV);
			planes.Cb[index] = sample(ref.Cb, halfWidth, base, halfWidth, cHalfH, cHalfV);
		}
	}
}

function averageMacroblock(planes, forward, backward, mbCol, mbRow, fw, bw, width, halfWidth) {
	const fwPlanes = new Planes(planes.w, planes.h);
	const bwPlanes = new Planes(planes.w, planes.h);
	predictMacroblock(fwPlanes, forward, mbCol, mbRow, fw, width, halfWidth);
	predictMacroblock(bwPlanes, backward, mbCol, mbRow, bw, width, halfWidth);

	const top = mbRow * 16;
	const left = mbCol * 16;
	for (let row = 0; row < 16; row++) {
		for (let col = 0; col < 16; col++) {
			const i = (top + row) * width + left + col;
			planes.Y[i] = (fwPlanes.Y[i] + bwPlanes.Y[i] + 1) >> 1;
		}
	}
	const cTop = mbRow * 8;
	const cLeft = mbCol * 8;
	for (let row = 0; row < 8; row++) {
		for (let col = 0; col < 8; col++) {
			const i = (cTop + row) * halfWidth + cLeft + col;
			planes.Cr[i] = (fwPlanes.Cr[i] + bwPlanes.Cr[i] + 1) >> 1;
			planes.Cb[i] = (fwPlanes.Cb[i] + bwPlanes.Cb[i] + 1) >> 1;
		}
	}
}

// Flat per-pixel residual added by a single non-intra DC coefficient,
// derived independently from the MPEG-1 dequantization rules.
function residualAdd(level, quantizerScale) {
	let dequant = (2 * Math.abs(level) + 1) * quantizerScale;
	if ((dequant & 1) === 0) {
		// The decoder oddifies even dequantized levels
		dequant -= 1;
	}
	return (dequant * 32 + 128) >> 8;
}

function addResidualBlock0(planes, mbCol, mbRow, add, width) {
	for (let row = 0; row < 8; row++) {
		for (let col = 0; col < 8; col++) {
			planes.Y[(mbRow * 16 + row) * width + mbCol * 16 + col] += add;
		}
	}
}

// ---------------------------------------------------------------------------
// Decoder driving helpers
// ---------------------------------------------------------------------------

function createDecoder(options) {
	const decoder = new M(Object.assign({
		decodeFirstFrame: false,
		decodeBFrames: true
	}, options));
	const frames = [];
	decoder.connect({
		resize() {},
		render(y, cr, cb) {
			frames.push({
				Y: Uint8ClampedArray.from(y),
				Cr: Uint8ClampedArray.from(cr),
				Cb: Uint8ClampedArray.from(cb)
			});
		}
	});
	return {decoder, frames};
}

function drain(decoder) {
	let ok = 0;
	while (decoder.decode()) {
		assert.ok(++ok < 1000);
	}
	return ok;
}

function runStream(stream, options) {
	const {decoder, frames} = createDecoder(options);
	decoder.write(0, stream);
	decoder.finish();
	const count = drain(decoder);
	return {decoder, frames, count, callbacks: frames.length};
}

function checkPlanesEqual(check, actual, expected, label) {
	assert.equal(actual.Y.length, expected.Y.length, label + ' Y size');
	check(planesEqual(actual.Y, expected.Y), label + ' luma bytes');
	check(planesEqual(actual.Cr, expected.Cr), label + ' Cr bytes');
	check(planesEqual(actual.Cb, expected.Cb), label + ' Cb bytes');
}

function planesEqual(a, b) {
	if (a.length !== b.length) {
		return false;
	}
	for (let i = 0; i < a.length; i++) {
		if (a[i] !== b[i]) {
			return false;
		}
	}
	return true;
}

function hashPlanes(frame) {
	return crypto.createHash('sha256')
		.update(frame.Y).update(frame.Cr).update(frame.Cb).digest('hex');
}

// Intra macroblock descriptor: six flat DC-only blocks, ordered
// [Y x4, Cb, Cr] to match the decoder's block 4/5 plane mapping.
function intraMb(address, y, cr, cb, macroblockType = 0x01) {
	return {
		address,
		type: PIC_I,
		macroblockType,
		flat: [y, y, y, y, cb, cr]
	};
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

const tests = [];

// ===========================================================================
// prediction
// ===========================================================================

// Forward-only prediction with positive and negative half-pel vectors,
// including chroma half-pel interpolation.
tests.push({
	group: 'prediction',
	name: 'forward half-pel vectors, positive and negative',
	run(check) {
		const width = 16;
		const vectors = [[1, 0], [-1, 0], [0, 1], [0, -1], [3, 2]];
		const builder = new StreamBuilder(width, 16);
		// Bitstream order: past anchor, future anchor, then the B pictures.
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 40, 120, 130)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 90, 100, 110)]);

		const expected = [];
		const past = new Planes(16, 16);
		fillMacroblock(past, 0, 0, 40, 120, 130);
		for (let i = 0; i < vectors.length; i++) {
			builder.pictureHeader(1, PIC_B, {
				fullPelForward: false, forwardFCode: 1,
				fullPelBackward: false, backwardFCode: 1
			});
			builder.slice(1, 2, [{
				address: 0,
				type: PIC_B,
				macroblockType: 0x08, // forward, no residual
				forward: vectors[i],
				fCodeForward: 1,
				fullPelForward: false
			}]);

			const model = new Planes(16, 16);
			predictMacroblock(model, past, 0, 0, vectors[i], 16, 8);
			expected.push(model);
		}

		const {frames, count} = runStream(builder.build());
		check(count === vectors.length + 2, 'all pictures delivered');
		check(frames.length === vectors.length + 2, 'renderer called per picture');
		for (let i = 0; i < vectors.length; i++) {
			// Display order: past anchor, B1..Bn, future anchor
			checkPlanesEqual(check, frames[1 + i], expected[i],
				'B forward vector ' + vectors[i].join(','));
		}
	}
});

// Backward-only prediction from the future anchor.
tests.push({
	group: 'prediction',
	name: 'backward half-pel prediction',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 30, 120, 120)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 80, 90, 140)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_B,
			macroblockType: 0x04, // backward only
			backward: [1, 1],
			fCodeBackward: 1,
			fullPelBackward: false
		}]);

		const future = new Planes(16, 16);
		fillMacroblock(future, 0, 0, 80, 90, 140);
		const model = new Planes(16, 16);
		predictMacroblock(model, future, 0, 0, [1, 1], 16, 8);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], model, 'backward half-pel');
	}
});

// Backward prediction carries its own f_code and residual bits.
tests.push({
	group: 'prediction',
	name: 'backward vector with backward f_code 2 residual bits',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 30, 120, 120)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 80, 90, 140)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 2
		});
		// H=2 uses one residual bit; V=1 uses only the motion code.
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_B,
			macroblockType: 0x04,
			backward: [2, 1],
			fCodeBackward: 2,
			fullPelBackward: false
		}]);

		const future = new Planes(16, 16);
		fillMacroblock(future, 0, 0, 80, 90, 140);
		const model = new Planes(16, 16);
		predictMacroblock(model, future, 0, 0, [2, 1], 16, 8);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], model, 'backward f_code 2 interpolation');
	}
});

// Bidirectional prediction: both sides interpolated, then (a+b+1)>>1.
tests.push({
	group: 'prediction',
	name: 'bidirectional half-pel average',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 40, 120, 130)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 90, 100, 110)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_B,
			macroblockType: 0x0c, // forward + backward
			forward: [1, 0],
			backward: [0, 1],
			fCodeForward: 1,
			fCodeBackward: 1,
			fullPelForward: false,
			fullPelBackward: false
		}]);

		const past = new Planes(16, 16);
		fillMacroblock(past, 0, 0, 40, 120, 130);
		const future = new Planes(16, 16);
		fillMacroblock(future, 0, 0, 90, 100, 110);
		const model = new Planes(16, 16);
		averageMacroblock(model, past, future, 0, 0, [1, 0], [0, 1], 16, 8);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], model, 'bidirectional average');
	}
});

// full_pel vectors are doubled to integer-pel offsets (no half filtering).
tests.push({
	group: 'prediction',
	name: 'full_pel forward and backward vectors',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 45, 121, 122)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 85, 95, 105)]);

		builder.pictureHeader(1, PIC_B, {
			fullPelForward: true, forwardFCode: 1,
			fullPelBackward: true, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_B,
			macroblockType: 0x0c,
			forward: [2, 0], // full-pel code 1 -> half-pel vector 2
			backward: [0, 2],
			fCodeForward: 1,
			fCodeBackward: 1,
			fullPelForward: true,
			fullPelBackward: true
		}]);

		const past = new Planes(16, 16);
		fillMacroblock(past, 0, 0, 45, 121, 122);
		const future = new Planes(16, 16);
		fillMacroblock(future, 0, 0, 85, 95, 105);
		const model = new Planes(16, 16);
		averageMacroblock(model, past, future, 0, 0, [2, 0], [0, 2], 16, 8);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], model, 'full-pel bidirectional');
	}
});

// f_code = 2 and f_code = 3 residual bits, including the modulo wraparound
// of the motion predictor. Wraparound happens on the accumulated predictor,
// so deltas are spread across macroblocks of a wide in-range picture.
tests.push({
	group: 'prediction',
	name: 'f_code residual bits and motion predictor wraparound',
	run(check) {
		const builder = new StreamBuilder(64, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 50, 120, 120),
			intraMb(1, 50, 120, 120),
			intraMb(2, 50, 120, 120),
			intraMb(3, 50, 120, 120)
		]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 70, 120, 120),
			intraMb(1, 70, 120, 120),
			intraMb(2, 70, 120, 120),
			intraMb(3, 70, 120, 120)
		]);

		// f_code 2 B picture. Predictor evolution (range -32..31):
		//   MB0 d=1  -> prev 1
		//   MB1 d=2  -> prev 3  (uses the r=1 residual bit)
		//   MB2 d=20 -> prev 23 (uses the r=1 residual bit)
		//   MB3 d=20 -> prev 43 -> 43 - 64 = -21 (modulo wrap)
		const deltas = [1, 2, 20, 20];
		const expectedVectors = [1, 3, 23, -21];
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 2,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, deltas.map((d, address) => ({
			address,
			type: PIC_B,
			macroblockType: 0x08,
			forward: [d, 0],
			fCodeForward: 2,
			fullPelForward: false
		})));

		const past = new Planes(64, 16);
		for (let mb = 0; mb < 4; mb++) {
			fillMacroblock(past, mb, 0, 50, 120, 120);
		}
		const model2 = new Planes(64, 16);
		expectedVectors.forEach((vector, mb) => {
			predictMacroblock(model2, past, mb, 0, [vector, 0], 64, 32);
		});

		// f_code 3 picture: residual field is two bits. d=5 reconstructs as
		// (|code|-1)*4 + r + 1 with code=2, r=0 -> 5. The following MBs use
		// d=0, so the predictor (and thus the vector) stays 5; every MB of
		// the slice is coded so no region keeps stale plane content.
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 3,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [0, 1, 2, 3].map((address) => ({
			address,
			type: PIC_B,
			macroblockType: 0x08,
			forward: [address === 0 ? 5 : 0, 0],
			fCodeForward: 3,
			fullPelForward: false
		})));
		const model3 = new Planes(64, 16);
		for (let mb = 0; mb < 4; mb++) {
			predictMacroblock(model3, past, mb, 0, [5, 0], 64, 32);
		}

		const {frames, count} = runStream(builder.build());
		check(count === 4, 'anchors plus two B pictures delivered');
		checkPlanesEqual(check, frames[1], model2, 'f_code 2 residual and wrap');
		checkPlanesEqual(check, frames[2], model3, 'f_code 3 residual bits');
	}
});

// An intra macroblock resets the inherited inter predictors: a skipped B
// macroblock following it must use zero vectors, not the previous inter MB.
tests.push({
	group: 'prediction',
	name: 'intra macroblock resets predictors inherited by following skip',
	run(check) {
		// 64x16, four MBs. MB0 inter forward [3,1]; MB1 intra; MB2 skipped
		// (reached by the increment to MB3); MB3 coded backward.
		const builder = new StreamBuilder(64, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 30, 120, 120),
			intraMb(1, 30, 120, 120),
			intraMb(2, 30, 120, 120),
			intraMb(3, 30, 120, 120)
		]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 70, 120, 120),
			intraMb(1, 70, 120, 120),
			intraMb(2, 70, 120, 120),
			intraMb(3, 70, 120, 120)
		]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [
			{
				address: 0, type: PIC_B, macroblockType: 0x08,
				forward: [3, 1], fCodeForward: 1, fullPelForward: false
			},
			intraMb(1, 55, 90, 95),
			// Increment 2 skips MB2; the intra MB above cleared the inter
			// predictor, so the skip must be a zero-vector forward copy.
			{
				address: 3, type: PIC_B, macroblockType: 0x04,
				backward: [1, 0], fCodeBackward: 1, fullPelBackward: false
			}
		]);

		const past = new Planes(64, 16);
		const future = new Planes(64, 16);
		for (let mb = 0; mb < 4; mb++) {
			fillMacroblock(past, mb, 0, 30, 120, 120);
			fillMacroblock(future, mb, 0, 70, 120, 120);
		}
		const model = new Planes(64, 16);
		predictMacroblock(model, past, 0, 0, [3, 1], 64, 32);
		fillMacroblock(model, 1, 0, 55, 90, 95);
		predictMacroblock(model, past, 2, 0, [0, 0], 64, 32); // skipped, reset
		predictMacroblock(model, future, 3, 0, [1, 0], 64, 32);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], model, 'intra reset before skipped MB');
	}
});

// Residuals are added exactly once on top of each prediction mode.
tests.push({
	group: 'prediction',	name: 'residual added once for forward, backward and bidirectional',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 3, [intraMb(0, 40, 120, 120)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 3, [intraMb(0, 80, 120, 120)]);

		const past = new Planes(16, 16);
		fillMacroblock(past, 0, 0, 40, 120, 120);
		const future = new Planes(16, 16);
		fillMacroblock(future, 0, 0, 80, 120, 120);
		const add = residualAdd(2, 3);
		// Hand derivation: level 2 -> oddified 5, 5*3=15, (15*32+128)>>8 = 2
		check(add === 2, 'independently derived residual at qscale 3 is +2');

		const configs = [
			{type: 0x0a, forward: [1, 0], backward: null},
			{type: 0x06, forward: null, backward: [1, 0]},
			{type: 0x0e, forward: [1, 0], backward: [0, 1]}
		];
		const models = [];
		configs.forEach((cfg) => {
			builder.pictureHeader(1, PIC_B, {
				fullPelForward: false, forwardFCode: 1,
				fullPelBackward: false, backwardFCode: 1
			});
			const mb = {
				address: 0,
				type: PIC_B,
				macroblockType: cfg.type,
				cbp: 0x20,
				levels: [2, 0, 0, 0, 0, 0],
				fCodeForward: 1,
				fCodeBackward: 1,
				fullPelForward: false,
				fullPelBackward: false
			};
			if (cfg.forward) { mb.forward = cfg.forward; }
			if (cfg.backward) { mb.backward = cfg.backward; }
			builder.slice(1, 3, [mb]);

			const model = new Planes(16, 16);
			if (cfg.type === 0x0a) {
				predictMacroblock(model, past, 0, 0, cfg.forward, 16, 8);
			}
			else if (cfg.type === 0x06) {
				predictMacroblock(model, future, 0, 0, cfg.backward, 16, 8);
			}
			else {
				averageMacroblock(model, past, future, 0, 0,
					cfg.forward, cfg.backward, 16, 8);
			}
			addResidualBlock0(model, 0, 0, add, 16);
			models.push(model);
		});

		const {frames} = runStream(builder.build());
		configs.forEach((cfg, i) => {
			checkPlanesEqual(check, frames[1 + i], models[i],
				'residual mode type 0x' + cfg.type.toString(16));
		});
	}
});

// Intra macroblocks inside B pictures and quantizer-scale updates.
tests.push({
	group: 'prediction',
	name: 'B intra macroblock and quantizer scale update',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 4, [intraMb(0, 40, 120, 120)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 4, [intraMb(0, 80, 120, 120)]);

		// B picture with a single intra macroblock: prediction is ignored.
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 4, [intraMb(0, 77, 88, 99)]);
		const intraModel = new Planes(16, 16);
		fillMacroblock(intraModel, 0, 0, 77, 88, 99);

		// B picture with quant update + forward prediction + residual.
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 4, [{
			address: 0,
			type: PIC_B,
			macroblockType: 0x1a, // quant + forward + pattern
			quantizerScale: 2,
			forward: [1, 0],
			fCodeForward: 1,
			fullPelForward: false,
			cbp: 0x20,
			levels: [2, 0, 0, 0, 0, 0]
		}]);
		const past = new Planes(16, 16);
		fillMacroblock(past, 0, 0, 40, 120, 120);
		const quantModel = new Planes(16, 16);
		predictMacroblock(quantModel, past, 0, 0, [1, 0], 16, 8);
		addResidualBlock0(quantModel, 0, 0, residualAdd(2, 2), 16);

		const {frames} = runStream(builder.build());
		checkPlanesEqual(check, frames[1], intraModel, 'B intra bytes');
		checkPlanesEqual(check, frames[2], quantModel, 'B quant update bytes');
	}
});

// Skipped B macroblocks inherit the previous coded inter prediction;
// consecutive skips and slice resets are exercised on multi-MB pictures.
tests.push({
	group: 'prediction',
	name: 'B skipped macroblocks inherit prediction, slice resets vectors',
	run(check) {
		// 64x16: four MBs in one slice. MB0 is coded with a forward vector;
		// MB1 and MB2 are skipped and must reuse it; MB3 is coded backward.
		let builder = new StreamBuilder(64, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 30, 120, 120),
			intraMb(1, 30, 120, 120),
			intraMb(2, 30, 120, 120),
			intraMb(3, 30, 120, 120)
		]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 70, 120, 120),
			intraMb(1, 70, 120, 120),
			intraMb(2, 70, 120, 120),
			intraMb(3, 70, 120, 120)
		]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		// Increment 4 reaches MB3, so MB1 and MB2 are reconstructed as
		// skipped macroblocks before MB3's own backward header is read.
		builder.slice(1, 2, [
			{
				address: 0,
				type: PIC_B,
				macroblockType: 0x08,
				forward: [2, 0],
				fCodeForward: 1,
				fullPelForward: false
			},
			{
				address: 3,
				type: PIC_B,
				macroblockType: 0x04,
				backward: [1, 0],
				fCodeBackward: 1,
				fullPelBackward: false
			}
		]);

		const past = new Planes(64, 16);
		for (let mb = 0; mb < 4; mb++) {
			fillMacroblock(past, mb, 0, 30, 120, 120);
		}
		const future = new Planes(64, 16);
		for (let mb = 0; mb < 4; mb++) {
			fillMacroblock(future, mb, 0, 70, 120, 120);
		}
		const skipModel = new Planes(64, 16);
		predictMacroblock(skipModel, past, 0, 0, [2, 0], 64, 32);
		predictMacroblock(skipModel, past, 1, 0, [2, 0], 64, 32); // skipped
		predictMacroblock(skipModel, past, 2, 0, [2, 0], 64, 32); // skipped
		predictMacroblock(skipModel, future, 3, 0, [1, 0], 64, 32);

		const skipped = runStream(builder.build());
		checkPlanesEqual(check, skipped.frames[1], skipModel, 'consecutive B skips');

		// 48x32: two slices of three MBs each. The nonzero vector used in
		// slice 1 must not leak into slice 2 after the slice reset.
		builder = new StreamBuilder(48, 32);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 30, 120, 120),
			intraMb(1, 30, 120, 120),
			intraMb(2, 30, 120, 120)
		]);
		builder.slice(2, 2, [
			intraMb(3, 30, 120, 120),
			intraMb(4, 30, 120, 120),
			intraMb(5, 30, 120, 120)
		]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [
			intraMb(0, 70, 120, 120),
			intraMb(1, 70, 120, 120),
			intraMb(2, 70, 120, 120)
		]);
		builder.slice(2, 2, [
			intraMb(3, 70, 120, 120),
			intraMb(4, 70, 120, 120),
			intraMb(5, 70, 120, 120)
		]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		// Slice 1: MB0 forward [3,1]; MB1 skipped; MB2 coded backward.
		builder.slice(1, 2, [
			{
				address: 0,
				type: PIC_B,
				macroblockType: 0x08,
				forward: [3, 1],
				fCodeForward: 1,
				fullPelForward: false
			},
			{
				address: 2,
				type: PIC_B,
				macroblockType: 0x04,
				backward: [0, 1],
				fCodeBackward: 1,
				fullPelBackward: false
			}
		]);
		// Slice 2: predictors reset. MB3 backward [1,0]; MB4 skipped and
		// inherits that backward prediction; MB5 coded forward [2,0].
		builder.slice(2, 2, [
			{
				address: 3,
				type: PIC_B,
				macroblockType: 0x04,
				backward: [1, 0],
				fCodeBackward: 1,
				fullPelBackward: false
			},
			{
				address: 5,
				type: PIC_B,
				macroblockType: 0x08,
				forward: [2, 0],
				fCodeForward: 1,
				fullPelForward: false
			}
		]);

		const past32 = new Planes(48, 32);
		const future32 = new Planes(48, 32);
		for (let mb = 0; mb < 6; mb++) {
			fillMacroblock(past32, mb % 3, (mb / 3) | 0, 30, 120, 120);
			fillMacroblock(future32, mb % 3, (mb / 3) | 0, 70, 120, 120);
		}
		const sliceModel = new Planes(48, 32);
		predictMacroblock(sliceModel, past32, 0, 0, [3, 1], 48, 24);
		predictMacroblock(sliceModel, past32, 1, 0, [3, 1], 48, 24); // skipped
		predictMacroblock(sliceModel, future32, 2, 0, [0, 1], 48, 24);
		predictMacroblock(sliceModel, future32, 0, 1, [1, 0], 48, 24);
		predictMacroblock(sliceModel, future32, 1, 1, [1, 0], 48, 24); // skipped
		predictMacroblock(sliceModel, past32, 2, 1, [2, 0], 48, 24);

		const sliced = runStream(builder.build());
		checkPlanesEqual(check, sliced.frames[1], sliceModel, 'slice predictor reset');
	}
});

// ===========================================================================
// reorder
// ===========================================================================

// Explicit I0/P3/B1/B2/P6/B4/B5 decode order and display reordering, plus
// the rule that B pictures never enter the P reference chain.
tests.push({
	group: 'reorder',
	name: 'decode order I0 P3 B1 B2 P6 B4 B5 displays 0..6',
	run(check) {
		// 16x16. Anchors carry recognizable flat levels; Bs use forward-only
		// prediction so the independent anchor chain stays simple.
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 20, 128, 128)]);

		// P3: forward zero-vector, motion-only MB -> copy of I0.
		builder.pictureHeader(3, PIC_P, {fullPelForward: false, forwardFCode: 1});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_P,
			macroblockType: 0x08,
			forward: [0, 0],
			fCodeForward: 1,
			fullPelForward: false
		}]);

		const bHeader = () => builder.pictureHeader(0, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		bHeader();
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [1, 0], fCodeForward: 1, fullPelForward: false
		}]);
		bHeader();
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [-1, 0], fCodeForward: 1, fullPelForward: false
		}]);

		// P6 predicts from P3 (which equals I0), forward zero vector.
		builder.pictureHeader(6, PIC_P, {fullPelForward: false, forwardFCode: 1});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_P,
			macroblockType: 0x08,
			forward: [0, 0],
			fCodeForward: 1,
			fullPelForward: false
		}]);

		bHeader();
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [0, 1], fCodeForward: 1, fullPelForward: false
		}]);
		bHeader();
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [0, -1], fCodeForward: 1, fullPelForward: false
		}]);

		const {decoder, frames} = createDecoder();
		decoder.write(0, builder.build());
		decoder.finish();

		// Drive decode manually so the per-success currentTime rule can be
		// checked after every delivered picture.
		let count = 0;
		let timingOk = true;
		while (decoder.decode()) {
			count++;
			if (Math.abs(decoder.currentTime - count / FRAME_RATE) >= 1e-9) {
				timingOk = false;
			}
		}
		check(count === 7, 'seven pictures delivered');
		check(frames.length === 7, 'seven renders');
		check(timingOk, 'currentTime is first pts + n/frameRate after each decode');

		// Independent expectations in display order 0..6.
		const i0 = new Planes(16, 16);
		fillMacroblock(i0, 0, 0, 20, 128, 128);
		const p3 = i0.clone();
		const b1 = new Planes(16, 16);
		predictMacroblock(b1, i0, 0, 0, [1, 0], 16, 8);
		const b2 = new Planes(16, 16);
		predictMacroblock(b2, i0, 0, 0, [-1, 0], 16, 8);
		const p6 = p3.clone();
		const b4 = new Planes(16, 16);
		predictMacroblock(b4, p3, 0, 0, [0, 1], 16, 8);
		const b5 = new Planes(16, 16);
		predictMacroblock(b5, p3, 0, 0, [0, -1], 16, 8);
		const expected = [i0, b1, b2, p3, b4, b5, p6];
		expected.forEach((model, i) => {
			checkPlanesEqual(check, frames[i], model, 'display frame ' + i);
		});

		// The future P must never be shown ahead of the Bs: first frame is I0.
		check(planesEqual(frames[0].Y, i0.Y), 'first displayed picture is I0');
		check(planesEqual(frames[6].Y, p6.Y), 'last displayed picture is P6');

		check(decoder.currentFrame === 7, 'currentFrame counter');
	}
});

// finish() only flushes the held anchor, and repeat calls are no-ops.
tests.push({
	group: 'reorder',
	name: 'finish drains delayed anchor once',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 25, 128, 128)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 75, 128, 128)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [0, 0], fCodeForward: 1, fullPelForward: false
		}]);

		const {decoder, frames} = createDecoder();
		decoder.write(0, builder.build());

		// Before finish: I0 and the B can be shown, the future anchor waits.
		check(decoder.decode() === true, 'first decode succeeds');
		check(decoder.decode() === true, 'second decode succeeds');
		check(frames.length === 2, 'anchor held back before finish');
		check(decoder.decode() === false, 'no more pictures without finish');
		check(frames.length === 2, 'false decode publishes nothing');

		decoder.finish();
		check(decoder.decode() === true, 'flush delivers last anchor');
		check(frames.length === 3, 'anchor delivered after finish');
		decoder.finish();
		check(decoder.decode() === false, 'drained decode is false');
		decoder.finish();
		check(decoder.decode() === false, 'repeated finish/decode are no-ops');
		check(frames.length === 3, 'no duplicate publication');
		check(Math.abs(decoder.currentTime - 3 / FRAME_RATE) < 1e-9,
			'time stops at final frame');
	}
});

// write() after finish() must reject explicitly.
tests.push({
	group: 'reorder',
	name: 'write after finish throws',
	run(check) {
		const {decoder} = createDecoder();
		decoder.finish();
		let threw = false;
		let message = '';
		try {
			decoder.write(0, new Uint8Array([0, 0, 1, 0xb3]));
		}
		catch (error) {
			// The decoder runs in a separate vm realm, so identity checks
			// against this realm's Error constructor do not hold.
			threw = error !== null && typeof error === 'object';
			message = String(error && error.message);
		}
		check(threw, 'write after finish throws');
		check(/finish/.test(message), 'error message mentions finish(): ' + message);
	}
});

// Two decoders interleaved keep independent state, and without a renderer
// decoding still advances exactly the same way.
tests.push({
	group: 'reorder',
	name: 'two instances interleaved and renderer-less decode',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 25, 128, 128)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 75, 128, 128)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [1, 0], fCodeForward: 1, fullPelForward: false
		}]);
		const stream = builder.build();

		const a = createDecoder();
		const b = createDecoder();
		a.decoder.write(0, stream);
		b.decoder.write(0, stream);
		a.decoder.finish();
		b.decoder.finish();

		let aCount = 0;
		let bCount = 0;
		for (let i = 0; i < 6; i++) {
			if (i % 2 === 0) {
				check(a.decoder.decode() === true, 'interleaved A decode');
				aCount++;
			}
			else {
				check(b.decoder.decode() === true, 'interleaved B decode');
				bCount++;
			}
		}
		check(aCount === 3 && bCount === 3, 'interleaved progress');
		check(a.decoder.decode() === false && b.decoder.decode() === false,
			'both drained');
		for (let i = 0; i < 3; i++) {
			check(hashPlanes(a.frames[i]) === hashPlanes(b.frames[i]),
				'instances produce identical frame ' + i);
			check(a.frames[i].Y !== b.frames[i].Y,
				'instances do not share plane buffers');
		}
		check(a.decoder.currentTime === b.decoder.currentTime,
			'independent timing matches');

		// Renderer-less decoder.
		const headless = new M({decodeFirstFrame: false, decodeBFrames: true});
		let callbacks = 0;
		headless.onDecodeCallback = () => callbacks++;
		headless.write(0, stream);
		headless.finish();
		let headlessCount = 0;
		while (headless.decode()) {
			headlessCount++;
		}
		check(headlessCount === 3, 'headless decoder delivers all pictures');
		check(callbacks === 3, 'headless callback per picture');
		check(Math.abs(headless.currentTime - 3 / FRAME_RATE) < 1e-9,
			'headless timing');
	}
});

// The first PTS is the display time origin: currentTime is firstPts + n/rate.
tests.push({
	group: 'reorder',
	name: 'non-zero first PTS is the timing origin',
	run(check) {
		const firstPts = 10;
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 25, 128, 128)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 75, 128, 128)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [0, 0], fCodeForward: 1, fullPelForward: false
		}]);

		const {decoder} = createDecoder();
		decoder.write(firstPts, builder.build());
		decoder.finish();
		let n = 0;
		while (decoder.decode()) {
			n++;
			check(
				Math.abs(decoder.currentTime - (firstPts + n / FRAME_RATE)) < 1e-9,
				'time origin after ' + n + ' pictures'
			);
		}
		check(n === 3, 'three pictures');
	}
});

// At most three complete Y/Cr/Cb plane sets exist at any time.
tests.push({
	group: 'reorder',
	name: 'plane pool never exceeds three complete sets',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 25, 128, 128)]);
		builder.pictureHeader(3, PIC_P, {fullPelForward: false, forwardFCode: 1});
		builder.slice(1, 2, [{
			address: 0, type: PIC_P, macroblockType: 0x08,
			forward: [0, 0], fCodeForward: 1, fullPelForward: false
		}]);
		for (const tr of [1, 2]) {
			builder.pictureHeader(tr, PIC_B, {
				fullPelForward: false, forwardFCode: 1,
				fullPelBackward: false, backwardFCode: 1
			});
			builder.slice(1, 2, [{
				address: 0, type: PIC_B, macroblockType: 0x08,
				forward: [1, 0], fCodeForward: 1, fullPelForward: false
			}]);
		}

		const {decoder} = createDecoder();
		decoder.write(0, builder.build());

		const countSets = () => {
			const yBuffers = new Set();
			const consider = (entry) => {
				if (entry) {
					yBuffers.add(entry.Y.buffer);
				}
			};
			for (const set of decoder.planePool) {
				yBuffers.add(set.Y.buffer);
			}
			for (const entry of decoder.reorderQueue) {
				consider(entry);
			}
			consider(decoder.lastAnchorEntry);
			consider(decoder.prevAnchorEntry);
			return yBuffers.size;
		};

		let observedThree = false;
		for (let i = 0; i < 4; i++) {
			decoder.decode();
			const sets = countSets();
			check(sets <= 3, 'at most three Y plane sets (' + sets + ')');
			observedThree = observedThree || sets === 3;
		}
		decoder.finish();
		while (decoder.decode()) {
			check(countSets() <= 3, 'drain stays within three sets');
		}
		check(observedThree, 'peak of three plane sets was observed');
		check(decoder.mbTempY.length === 256 && decoder.mbTempCr.length === 64,
			'bidirectional scratch is macroblock sized');
	}
});

// ===========================================================================
// compatibility
// ===========================================================================

// The external 12-frame fixture matches the independent display-order YUV.
tests.push({
	group: 'compatibility',
	name: 'external bframes.m1v matches bframes.yuv within tolerance',
	run(check) {
		const J = load();
		const decoder = new J.Decoder.MPEG1Video({
			decodeFirstFrame: false,
			decodeBFrames: true
		});
		const reference = fs.readFileSync(path.join(FIXTURES, 'bframes.yuv'));
		let frames = 0;
		let maxError = 0;
		let total = 0;
		let samples = 0;
		decoder.connect({
			resize(w, h) {
				check(w === 48 && h === 32, 'fixture dimensions');
			},
			render(y, cr, cb) {
				const planes = [y, cb, cr];
				let offset = frames * 2304;
				for (const plane of planes) {
					for (const value of plane) {
						const error = Math.abs(value - reference[offset++]);
						maxError = Math.max(maxError, error);
						total += error;
						samples++;
					}
				}
				frames++;
			}
		});
		decoder.write(0, fs.readFileSync(path.join(FIXTURES, 'bframes.m1v')));
		decoder.finish();
		const count = drain(decoder);
		check(count === 12, 'twelve pictures');
		check(frames === 12, 'twelve renders');
		check(maxError <= 4, 'max pixel error <= 4 (got ' + maxError + ')');
		check(total / samples <= 1,
			'mean absolute error <= 1 (got ' + total / samples + ')');
		check(Math.abs(decoder.currentTime - 12 / FRAME_RATE) < 1e-9,
			'fixture timing');
	}
});

// Legacy mode keeps the original I/P behavior and B-frame gap.
tests.push({
	group: 'compatibility',
	name: 'legacy mode preserves I/P hashes and skips B pictures',
	run(check) {
		const expectedHashes = JSON.parse(fs.readFileSync(
			path.join(__dirname, '..', 'task_support', 'ip-hashes.json'), 'utf8'));

		const J = load();
		const decoder = new J.Decoder.MPEG1Video({decodeFirstFrame: false});
		const hashes = [];
		decoder.connect({
			resize() {},
			render(y, cr, cb) {
				hashes.push(crypto.createHash('sha256')
					.update(y).update(cr).update(cb).digest('hex'));
			}
		});
		decoder.write(0, fs.readFileSync(path.join(FIXTURES, 'ip.m1v')));
		const ipCount = drain(decoder);
		check(ipCount === 12, 'legacy I/P count');
		check(JSON.stringify(hashes) === JSON.stringify(expectedHashes),
			'legacy I/P pixels byte-identical');

		const legacyB = new J.Decoder.MPEG1Video({decodeFirstFrame: false});
		let legacyRenders = 0;
		legacyB.connect({resize() {}, render() { legacyRenders++; }});
		legacyB.write(0, fs.readFileSync(path.join(FIXTURES, 'bframes.m1v')));
		drain(legacyB);
		check(legacyRenders === 5, 'legacy B gap: only I/P rendered');
		check(typeof legacyB.finish === 'function', 'finish exists in legacy mode');
	}
});

// A stream without B pictures decoded in the new mode yields identical
// pixels to the legacy decoder.
tests.push({
	group: 'compatibility',
	name: 'B-enabled decoder on I/P-only stream matches legacy pixels',
	run(check) {
		const expectedHashes = JSON.parse(fs.readFileSync(
			path.join(__dirname, '..', 'task_support', 'ip-hashes.json'), 'utf8'));
		const J = load();
		const decoder = new J.Decoder.MPEG1Video({
			decodeFirstFrame: false,
			decodeBFrames: true
		});
		const hashes = [];
		decoder.connect({
			resize() {},
			render(y, cr, cb) {
				hashes.push(crypto.createHash('sha256')
					.update(y).update(cr).update(cb).digest('hex'));
			}
		});
		decoder.write(0, fs.readFileSync(path.join(FIXTURES, 'ip.m1v')));
		decoder.finish();
		const count = drain(decoder);
		check(count === 12, 'twelve I/P pictures in new mode');
		check(JSON.stringify(hashes) === JSON.stringify(expectedHashes),
			'no-B material keeps identical pixels');
		check(Math.abs(decoder.currentTime - 12 / FRAME_RATE) < 1e-9,
			'no-B timing');
	}
});

// Pure-DC synthetic streams are compared byte-for-byte, including a P
// picture with nonzero residual and quantizer handling.
tests.push({
	group: 'compatibility',
	name: 'hand-built pure DC streams compare byte for byte',
	run(check) {
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 33, 44, 55)]);
		builder.pictureHeader(1, PIC_P, {fullPelForward: false, forwardFCode: 1});
		builder.slice(1, 2, [{
			address: 0,
			type: PIC_P,
			macroblockType: 0x12, // quant + motion + pattern
			quantizerScale: 2,
			forward: [0, 0],
			fCodeForward: 1,
			fullPelForward: false,
			cbp: 0x20,
			levels: [2, 0, 0, 0, 0, 0]
		}]);

		const {frames, count} = runStream(builder.build());
		check(count === 2, 'two pictures');

		const iModel = new Planes(16, 16);
		fillMacroblock(iModel, 0, 0, 33, 44, 55);
		checkPlanesEqual(check, frames[0], iModel, 'pure DC intra');

		const pModel = iModel.clone();
		addResidualBlock0(pModel, 0, 0, residualAdd(2, 2), 16);
		checkPlanesEqual(check, frames[1], pModel, 'pure DC inter with residual');
	}
});

// decodeFirstFrame still works in B mode: the first write makes the first
// display picture (the opening anchor) available without an explicit decode.
tests.push({
	group: 'compatibility',
	name: 'decodeFirstFrame true delivers the first picture during write',
	run(check) {
		const J = load();
		const builder = new StreamBuilder(16, 16);
		builder.pictureHeader(0, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 60, 100, 110)]);
		builder.pictureHeader(2, PIC_I, {});
		builder.slice(1, 2, [intraMb(0, 90, 100, 110)]);
		builder.pictureHeader(1, PIC_B, {
			fullPelForward: false, forwardFCode: 1,
			fullPelBackward: false, backwardFCode: 1
		});
		builder.slice(1, 2, [{
			address: 0, type: PIC_B, macroblockType: 0x08,
			forward: [0, 0], fCodeForward: 1, fullPelForward: false
		}]);

		const rendered = [];
		const decoder = new J.Decoder.MPEG1Video({
			decodeFirstFrame: true,
			decodeBFrames: true
		});
		decoder.connect({resize() {}, render(y) { rendered.push(Uint8ClampedArray.from(y)); }});
		decoder.write(0, builder.build());
		check(rendered.length === 1, 'write auto-decodes one display picture');
		check(decoder.currentFrame === 1, 'currentFrame reflects the first picture');

		decoder.finish();
		let count = 1;
		while (decoder.decode()) {
			count++;
		}
		check(count === 3, 'remaining pictures decode after finish');
		check(rendered.length === 3, 'all three pictures rendered exactly once');
	}
});

module.exports = tests;
