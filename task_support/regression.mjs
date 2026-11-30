import {test} from 'node:test';
import {check} from './taskcheck.mjs';
import {createGlyphEditSession, encodeAlphaSDF} from '../index.js';

const radius = 3;
const cutoff = 0.25;
const reach = Math.ceil(radius) + 1;

// independent O(n^2) reference, including the ring of transparent seeds outside
// the bitmap; mirrors the seed and encoding conventions of the generation path
function bruteForce(coverage, w, h) {
    const result = new Uint8ClampedArray(w * h);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            let outer = 1e20;
            let inner = 1e20;
            for (let j = -1; j <= h; j++) {
                for (let i = -1; i <= w; i++) {
                    const inBounds = j >= 0 && j < h && i >= 0 && i < w;
                    const a = inBounds ? coverage[j * w + i] : 0;
                    const d = (x - i) * (x - i) + (y - j) * (y - j);
                    const q = 0.5 - Math.pow(a / 255, 1 / 2.2);
                    if (a !== 0) outer = Math.min(outer, d + Math.max(0, q * Math.abs(q)));
                    if (a !== 255) inner = Math.min(inner, d + Math.max(0, -q * Math.abs(q)));
                }
            }
            result[y * w + x] = 255 * (1 - cutoff) - (255 / radius) * (Math.sqrt(outer) - Math.sqrt(inner));
        }
    }
    return result;
}

function expectThrow(fn, message) {
    let threw = false;
    try {
        fn();
    } catch (e) {
        threw = true;
    }
    check(threw, message);
}

// apply a returned update rectangle onto a full-texture copy
function paint(base, result, w) {
    const out = base.slice();
    for (let y = 0; y < result.height; y++) {
        out.set(
            result.data.subarray(y * result.width, (y + 1) * result.width),
            (result.y + y) * w + result.x
        );
    }
    return out;
}

// a glyph-like shape: opaque block, a thin horizontal stem and soft edge pixels
function makeShape(w, h) {
    const alpha = new Uint8Array(w * h);
    for (let y = 3; y <= 9; y++) {
        for (let x = 4; x <= 11; x++) alpha[y * w + x] = 255;
    }
    for (let x = 2; x < 4; x++) alpha[6 * w + x] = 255; // thin stem reaching left
    alpha[3 * w + 3] = 128; // semi-transparent edge pixel
    alpha[9 * w + 12] = 90; // another partial-coverage pixel
    alpha[6 * w + 2] = 200;
    return alpha;
}

test('incrementalErase', () => {
    const w = 18;
    const h = 16;
    const original = makeShape(w, h);
    const session = createGlyphEditSession(original, w, h, w, {radius, cutoff});

    // initial snapshot matches both the full rebuild and an independent reference
    const initial = encodeAlphaSDF(original, w, h, w, radius, cutoff);
    check(session.snapshot() instanceof Uint8ClampedArray, 'snapshot is a Uint8ClampedArray');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(initial)), 'initial snapshot matches full rebuild');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(bruteForce(original, w, h))),
        'full rebuild matches the independent distance reference');

    // snapshots are independent copies
    const snap1 = session.snapshot();
    snap1[0] = 255 - snap1[0];
    check(!Buffer.from(session.snapshot()).equals(Buffer.from(snap1)), 'snapshot returns a defensive copy');

    // erase the thin stem (fully transparent brush), including its soft edge
    const eraseStem = [
        {x: 2, y: 6, width: 2, height: 1, stride: 2, data: new Uint8Array([0, 0])},
        {x: 2, y: 5, width: 1, height: 1, stride: 1, data: new Uint8Array([0])}
    ];
    const edited = original.slice();
    edited[6 * w + 2] = 0;
    edited[6 * w + 3] = 0;
    edited[5 * w + 2] = 0;

    const result = session.update(eraseStem);
    const expected = encodeAlphaSDF(edited, w, h, w, radius, cutoff);
    check(Buffer.from(session.snapshot()).equals(Buffer.from(expected)),
        'erase snapshot matches full rebuild byte for byte');
    check(result.data.length === result.width * result.height, 'returned data is compact');
    check(result.data.length > 0, 'erase changed encoded bytes');
    check(Buffer.from(paint(initial, result, w)).equals(Buffer.from(expected)),
        'returned rectangle writes back exactly the changed bytes');

    // the update window is driven by the change + radius, not the whole texture
    check(result.workPixels > 0 && Number.isSafeInteger(result.workPixels), 'workPixels is a safe integer');
    check(result.workPixels < w * h, 'a local erase does not process the whole texture');

    // repeating the same erase changes nothing: empty data, zero work
    const repeat = session.update(eraseStem);
    check(repeat.data.length === 0 && repeat.width === 0 && repeat.height === 0, 'no-op erase returns empty data');
    check(repeat.workPixels === 0, 'no-op erase does no distance work');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(expected)), 'no-op erase leaves state untouched');

    // repeated, widening erase: now cut into the opaque block and a soft pixel
    const eraseMore = {x: 4, y: 6, width: 3, height: 1, stride: 3, data: new Uint8Array([0, 0, 0])};
    const edited2 = edited.slice();
    edited2.set([0, 0, 0], 6 * w + 4);
    const result2 = session.update([eraseMore]);
    const expected2 = encodeAlphaSDF(edited2, w, h, w, radius, cutoff);
    check(Buffer.from(session.snapshot()).equals(Buffer.from(expected2)),
        'second erase matches full rebuild byte for byte');
    check(Buffer.from(paint(expected, result2, w)).equals(Buffer.from(expected2)),
        'second erase rectangle covers all newly changed bytes');

    // semi-transparent pixels away from the erases are preserved
    check(session.snapshot()[3 * w + 3] === expected2[3 * w + 3], 'distant soft pixel keeps rebuild value');
});

test('incrementalBatch', () => {
    const w = 20;
    const h = 18;
    const stride = w + 3; // padded source layout
    const original = makeShape(w, h);
    const padded = new Uint8Array(h * stride);
    for (let y = 0; y < h; y++) padded.set(original.subarray(y * w, (y + 1) * w), y * stride);

    const session = createGlyphEditSession(padded, w, h, stride, {radius, cutoff});
    const expectedCoverage = original.slice();

    // overlapping patches: the later one wins in the shared region; mixed
    // fully-transparent, semi-transparent and opaque brush pixels, custom strides
    const patches = [
        {x: 5, y: 4, width: 4, height: 3, stride: 6,
            data: new Uint8Array([10, 20, 30, 40, 0, 0, 11, 21, 31, 41, 0, 0, 12, 22, 23, 24, 0, 0])},
        {x: 7, y: 5, width: 3, height: 2, stride: 3,
            data: new Uint8Array([0, 150, 255, 77, 0, 200])}
    ];
    for (const p of patches) {
        for (let row = 0; row < p.height; row++) {
            expectedCoverage.set(p.data.subarray(row * p.stride, row * p.stride + p.width),
                (p.y + row) * w + p.x);
        }
    }

    const result = session.update(patches);
    const expected = encodeAlphaSDF(expectedCoverage, w, h, w, radius, cutoff);
    check(Buffer.from(session.snapshot()).equals(Buffer.from(expected)),
        'batched overlapping patches match full rebuild (later patch wins)');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(bruteForce(expectedCoverage, w, h))),
        'batched result matches the independent reference');
    check(Buffer.from(paint(encodeAlphaSDF(original, w, h, w, radius, cutoff), result, w))
        .equals(Buffer.from(expected)), 'batch rectangle writes back all changed bytes');

    // an empty batch is a no-op
    const nothing = session.update(Array(0));
    check(nothing.data.length === 0 && nothing.workPixels === 0, 'empty batch does no work');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(expected)), 'empty batch leaves state untouched');

    // illegal batches must throw before mutating anything
    const before = session.snapshot();
    expectThrow(() => session.update([{x: w, y: 0, width: 1, height: 1, stride: 1, data: new Uint8Array(1)}]),
        'patch outside the texture is rejected');
    expectThrow(() => session.update([{x: 0, y: 0, width: 1, height: 1, stride: 0, data: new Uint8Array(1)}]),
        'patch stride smaller than width is rejected');
    expectThrow(() => session.update([{x: 0, y: 0, width: 2, height: 2, stride: 2, data: new Uint8Array(3)}]),
        'short patch data is rejected');
    expectThrow(() => session.update([{x: -1, y: 0, width: 1, height: 1, stride: 1, data: new Uint8Array(1)}]),
        'negative patch origin is rejected');
    expectThrow(() => session.update('nope'), 'non-array batch is rejected');
    expectThrow(() => session.update([null]), 'null patch is rejected');
    check(Buffer.from(session.snapshot()).equals(Buffer.from(before)),
        'rejected batches leave the previous state intact');

    // illegal layouts and options never construct a session
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 2, {radius: 0, cutoff}),
        'radius must be positive');
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 2, {radius: NaN, cutoff}),
        'radius must be finite');
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 2, {radius: Infinity, cutoff}),
        'infinite radius is rejected');
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 2, {radius, cutoff: 1.5}),
        'cutoff above 1 is rejected');
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 2, {radius, cutoff: -0.1}),
        'negative cutoff is rejected');
    expectThrow(() => createGlyphEditSession(new Uint8Array(3), 2, 2, 2, {radius, cutoff}),
        'alpha buffer too small for the layout is rejected');
    expectThrow(() => createGlyphEditSession(new Uint8Array(4), 2, 2, 1, {radius, cutoff}),
        'stride smaller than width is rejected');
    expectThrow(() => createGlyphEditSession([0, 0, 0, 0], 2, 2, 2, {radius, cutoff}),
        'non-typed-array alpha is rejected');

    // edge-of-texture brush: outside seeds define the distance, window clamps
    const edge = session.update([
        {x: 0, y: 0, width: 2, height: 2, stride: 2, data: new Uint8Array([255, 128, 64, 0])}
    ]);
    expectedCoverage[0] = 255;
    expectedCoverage[1] = 128;
    expectedCoverage[w] = 64;
    expectedCoverage[w + 1] = 0;
    const edgeExpected = encodeAlphaSDF(expectedCoverage, w, h, w, radius, cutoff);
    check(Buffer.from(session.snapshot()).equals(Buffer.from(edgeExpected)),
        'edge brush matches full rebuild with transparent outside seeds');
    check(edge.x === 0 && edge.y === 0, 'edge window clamps to the texture origin');
    check(edge.workPixels < w * h, 'edge brush does not scan the whole texture');
});

test('incrementalWindow', () => {
    // the same medium brush applied in a small and a much larger texture
    const pw = 5;
    const ph = 3;
    const brush = new Uint8Array(pw * ph);
    for (let i = 0; i < brush.length; i++) brush[i] = (i * 37) % 256;

    function run(w, h, x, y) {
        const session = createGlyphEditSession(new Uint8Array(w * h), w, h, w, {radius, cutoff});
        const result = session.update([{x, y, width: pw, height: ph, stride: pw, data: brush}]);
        const edited = new Uint8Array(w * h);
        for (let row = 0; row < ph; row++) {
            edited.set(brush.subarray(row * pw, (row + 1) * pw), (y + row) * w + x);
        }
        const rebuilt = encodeAlphaSDF(edited, w, h, w, radius, cutoff);
        check(Buffer.from(session.snapshot()).equals(Buffer.from(rebuilt)),
            'windowed update equals the full rebuild');
        return result;
    }

    // expected compute window for a brush painted onto an empty texture:
    // the change box only covers non-zero brush bytes, then two `reach` halos
    // (eligibility + compute), clamped to the texture
    function expectedWork(w, h, x, y) {
        let cx0 = x + pw, cy0 = y + ph, cx1 = x, cy1 = y;
        for (let row = 0; row < ph; row++) {
            for (let col = 0; col < pw; col++) {
                if (brush[row * pw + col] !== 0) {
                    cx0 = Math.min(cx0, x + col);
                    cy0 = Math.min(cy0, y + row);
                    cx1 = Math.max(cx1, x + col + 1);
                    cy1 = Math.max(cy1, y + row + 1);
                }
            }
        }
        const wx = Math.max(0, cx0 - 2 * reach);
        const wy = Math.max(0, cy0 - 2 * reach);
        const ww = Math.min(w, cx1 + 2 * reach) - wx;
        const wh = Math.min(h, cy1 + 2 * reach) - wy;
        return ww * wh;
    }

    const small = run(26, 24, 8, 8);
    const large = run(120, 100, 57, 48);

    // identical interior brush => identical compute window, independent of texture size
    // (both textures are large enough here that the window never clamps)
    check(small.workPixels === expectedWork(26, 24, 8, 8),
        'small-texture work window is the change box plus both halos');
    check(large.workPixels === expectedWork(120, 100, 57, 48),
        'large-texture work window stays brush-sized');
    check(small.workPixels === large.workPixels,
        'the same brush costs the same work in a larger texture');
    check(large.workPixels < 120 * 100, 'one stroke never scans the whole large texture');
    check(large.workPixels <= 25 * 25, 'intermediate brush stays a small bounded window');

    // two disjoint patches in one batch share a single grown union window:
    // the work count is one window, not two passes multiplied together
    const big = createGlyphEditSession(new Uint8Array(120 * 100), 120, 100, 120, {radius, cutoff});
    const batch = big.update([
        {x: 20, y: 20, width: 2, height: 2, stride: 2, data: new Uint8Array([255, 255, 255, 255])},
        {x: 40, y: 24, width: 2, height: 2, stride: 2, data: new Uint8Array([128, 128, 128, 128])}
    ]);
    // union box x:20..42 y:20..26; eligibility and compute window each add a reach halo
    const unionWork = (42 + 2 * reach - (20 - 2 * reach)) * (26 + 2 * reach - (20 - 2 * reach));
    check(batch.workPixels === unionWork,
        'a batch is one union window, not per-patch passes multiplied');
    check(batch.workPixels < 120 * 100, 'batched work stays local');

    // repeating the identical batch does no work at all
    const repeat = big.update([
        {x: 20, y: 20, width: 2, height: 2, stride: 2, data: new Uint8Array([255, 255, 255, 255])},
        {x: 40, y: 24, width: 2, height: 2, stride: 2, data: new Uint8Array([128, 128, 128, 128])}
    ]);
    check(repeat.data.length === 0 && repeat.workPixels === 0,
        'repeated identical batch reports zero input pixels');

    // a brush touching the corner gets a clamped window and still matches rebuild
    const corner = createGlyphEditSession(new Uint8Array(60 * 50), 60, 50, 60, {radius, cutoff});
    const cornerResult = corner.update([
        {x: 0, y: 0, width: 3, height: 2, stride: 3, data: new Uint8Array([255, 200, 100, 50, 25, 0])}
    ]);
    const cornerAlpha = new Uint8Array(60 * 50);
    cornerAlpha.set([255, 200, 100], 0);
    cornerAlpha.set([50, 25, 0], 60);
    check(Buffer.from(corner.snapshot())
        .equals(Buffer.from(encodeAlphaSDF(cornerAlpha, 60, 50, 60, radius, cutoff))),
        'clamped corner window matches the full rebuild');
    // the negative-side halos clamp to the texture edge; positive-side halos remain
    check(cornerResult.workPixels === (3 + 2 * reach) * (2 + 2 * reach),
        'corner work window is clamped, not grown past the texture edge');
    check(cornerResult.x >= 0 && cornerResult.y >= 0 &&
        cornerResult.x + cornerResult.width <= 60 && cornerResult.y + cornerResult.height <= 50,
        'corner result rectangle stays inside the texture');
});
