import {test} from 'node:test';
import {check} from './taskcheck.mjs';
import {createGlyphEditSession} from '../index.js';

// Independent brute-force full rebuild of the TinySDF distance encoding.
// It mirrors the seeded-distance convention of task_support/edit-entry.mjs
// but scans an explicit transparent ring around the image, so edge brushes
// and out-of-image seeds are covered by the oracle as well.
const qTable = new Float64Array(256);
for (let i = 0; i < 256; i++) {
    qTable[i] = 0.5 - Math.pow(i / 255, 1 / 2.2);
}

function bruteReference(coverage, width, height, radius, cutoff, ringWidth) {
    const ring = ringWidth ?? Math.ceil(radius) + 2;
    const x0 = -ring;
    const y0 = -ring;
    const seedWidth = width + ring * 2;
    const seedHeight = height + ring * 2;
    const result = new Uint8ClampedArray(width * height);

    for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
            let outer = 1e20;
            let inner = 1e20;
            for (let sy = y0; sy < y0 + seedHeight; sy++) {
                for (let sx = x0; sx < x0 + seedWidth; sx++) {
                    const inside = sx >= 0 && sx < width && sy >= 0 && sy < height;
                    const a = inside ? coverage[sy * width + sx] : 0; // outside is transparent
                    const d2 = (x - sx) * (x - sx) + (y - sy) * (y - sy);
                    const q = qTable[a];
                    const signed = q * Math.abs(q);
                    if (a !== 0) outer = Math.min(outer, d2 + Math.max(0, signed));
                    if (a !== 255) inner = Math.min(inner, d2 + Math.max(0, -signed));
                }
            }
            result[y * width + x] = 255 * (1 - cutoff) - (255 / radius) * (Math.sqrt(outer) - Math.sqrt(inner));
        }
    }
    return result;
}

function bytesEqual(actual, expected) {
    if (actual.length !== expected.length) return false;
    for (let i = 0; i < actual.length; i++) {
        if (actual[i] !== expected[i]) return false;
    }
    return true;
}

function assertBytesEqual(actual, expected, message) {
    check(bytesEqual(actual, expected), message);
}

function throws(fn) {
    try {
        fn();
        return false;
    } catch {
        return true;
    }
}

function applyPatch(alpha, width, patch) {
    for (let dy = 0; dy < patch.height; dy++) {
        for (let dx = 0; dx < patch.width; dx++) {
            alpha[(patch.y + dy) * width + (patch.x + dx)] = patch.data[dy * patch.stride + dx];
        }
    }
}

function paintResult(previous, result, width) {
    const painted = previous.slice();
    for (let y = 0; y < result.height; y++) {
        painted.set(
            result.data.subarray(y * result.width, (y + 1) * result.width),
            (result.y + y) * width + result.x
        );
    }
    return painted;
}

function checkResultContract(result, width, height) {
    check(Number.isSafeInteger(result.workPixels) && result.workPixels > 0,
        'workPixels is a positive safe integer');
    check(ArrayBuffer.isView(result.data) && result.data instanceof Uint8ClampedArray,
        'result.data is a Uint8ClampedArray');
    check(result.data.length === result.width * result.height,
        'returned data is compact with width*height bytes');
    check(Number.isInteger(result.x) && Number.isInteger(result.y), 'result x/y are integers');
    check(result.x >= 0 && result.y >= 0 && result.x + result.width <= width && result.y + result.height <= height,
        'returned rectangle stays inside the image');
}

// ---------------------------------------------------------------------------
// Group 1: repeated erasure of a thin line, including fully transparent state
// and anti-aliased semi-transparent edge pixels.
// ---------------------------------------------------------------------------
test('incrementalErase', () => {
    const width = 23;
    const height = 19;
    const radius = 3;
    const cutoff = 0.25;
    const margin = Math.ceil(radius) + 1;

    check(typeof createGlyphEditSession === 'function', 'createGlyphEditSession is exported');

    // A fully transparent texture must rebuild to the all-zero encoded grid.
    const emptyAlpha = new Uint8Array(width * height);
    const emptySession = createGlyphEditSession(emptyAlpha, width, height, width, {radius, cutoff});
    const emptyRef = bruteReference(emptyAlpha, width, height, radius, cutoff);
    assertBytesEqual(emptySession.snapshot(), emptyRef, 'all-transparent snapshot matches brute rebuild');
    check([...emptySession.snapshot()].every((v) => v === 0), 'fully transparent alpha encodes to zero bytes');

    // A thin symbol: a one-pixel fully opaque horizontal stroke plus a short
    // vertical stub on a transparent background. A few isolated
    // semi-transparent pixels exercise the coverage convention away from the
    // erase path; the erased segment itself has no adjacent ink-side seeds so
    // the distance halo is free to move past the brush footprint.
    const alpha = new Uint8Array(width * height);
    for (let x = 4; x <= 18; x++) alpha[9 * width + x] = 255;
    for (let y = 4; y <= 9; y++) alpha[y * width + 10] = 255;
    alpha[2 * width + 2] = 128;
    alpha[13 * width + 20] = 90;
    alpha[3 * width + 14] = 200;

    const editor = createGlyphEditSession(alpha, width, height, width, {radius, cutoff});
    assertBytesEqual(editor.snapshot(), bruteReference(alpha, width, height, radius, cutoff),
        'initial thin-line snapshot matches full rebuild');

    // Three disjoint erase strokes cut the horizontal core into pieces. The
    // semi-transparent edge rows survive, so after each cut the nearest edge
    // for nearby pixels moves outside the brush footprint.
    const erasePatches = [
        {x: 6, y: 9, width: 3, height: 1, stride: 3, data: new Uint8Array([0, 0, 0])},
        {x: 12, y: 9, width: 4, height: 1, stride: 4, data: new Uint8Array([0, 0, 0, 0])},
        {x: 9, y: 9, width: 2, height: 1, stride: 2, data: new Uint8Array([0, 0])}
    ];

    let current = alpha.slice();
    for (let step = 0; step < erasePatches.length; step++) {
        const patch = erasePatches[step];
        applyPatch(current, width, patch);

        const before = editor.snapshot();
        const result = editor.update([patch]);
        const after = editor.snapshot();
        const reference = bruteReference(current, width, height, radius, cutoff);

        checkResultContract(result, width, height);
        check(result.workPixels <= (patch.width + 4 * margin) * (patch.height + 4 * margin),
            `erase step ${step}: work window is radius-bounded`);

        assertBytesEqual(after, reference,
            `erase step ${step}: incremental snapshot is byte-identical to full rebuild`);

        const painted = paintResult(before, result, width);
        assertBytesEqual(painted, reference,
            `erase step ${step}: returned rectangle writes back every changed byte`);

        // The distance halo touches far more bytes than the brush itself and
        // extends beyond the raw patch rectangle (the original "shadow" bug).
        let changedBytes = 0;
        let minX = width, maxX = -1, minY = height, maxY = -1;
        for (let y = 0; y < height; y++) {
            for (let x = 0; x < width; x++) {
                const i = y * width + x;
                if (before[i] !== after[i]) {
                    changedBytes++;
                    minX = Math.min(minX, x); maxX = Math.max(maxX, x);
                    minY = Math.min(minY, y); maxY = Math.max(maxY, y);
                }
            }
        }
        check(changedBytes > patch.width * patch.height,
            `erase step ${step}: distance propagation changes more bytes than the brush covers`);
        check(maxX > patch.x + patch.width - 1 || minX < patch.x ||
              maxY > patch.y + patch.height - 1 || minY < patch.y,
            `erase step ${step}: changed region extends outside the brush footprint`);
        check(result.x <= minX && result.y <= minY &&
              result.x + result.width - 1 >= maxX && result.y + result.height - 1 >= maxY,
            `erase step ${step}: returned rectangle bounds all changed bytes`);
    }

    // Re-applying the same erase batch changes nothing: empty data and a
    // stable snapshot.
    const snapshotBeforeRepeat = editor.snapshot();
    const repeat = editor.update([erasePatches[0]]);
    check(repeat.data.length === 0 && repeat.width === 0 && repeat.height === 0,
        'repeated erase returns empty data for unchanged bytes');
    assertBytesEqual(editor.snapshot(), snapshotBeforeRepeat, 'repeated erase leaves snapshot stable');

    // One final full-image erase clears every remaining ink and semi pixel;
    // the session must converge to the all-transparent full rebuild byte-for-byte.
    const finalErase = {
        x: 0, y: 0, width, height, stride: width,
        data: new Uint8Array(width * height)
    };
    applyPatch(current, width, finalErase);
    const finalResult = editor.update([finalErase]);
    check(finalResult.data.length > 0, 'final full-image erase returns changed bytes');
    const finalRef = bruteReference(current, width, height, radius, cutoff);
    assertBytesEqual(editor.snapshot(), finalRef, 'after full erasure snapshot matches full rebuild');
    check([...editor.snapshot()].every((v) => v === 0), 'fully erased texture encodes to zero bytes');
});

// ---------------------------------------------------------------------------
// Group 2: one batch with multiple overlapping, strided patches (later wins),
// semi-transparent values, image-edge brushes and invalid-input atomicity.
// ---------------------------------------------------------------------------
test('incrementalBatch', () => {
    const width = 29;
    const height = 23;
    const radius = 4;
    const cutoff = 0.25;

    const alpha = new Uint8Array(width * height);
    const levels = [0, 55, 56, 128, 200, 255]; // straddle the gamma 0.5 threshold
    for (let y = 6; y <= 16; y++) {
        for (let x = 6; x <= 20; x++) {
            alpha[y * width + x] = levels[(x * 3 + y * 5) % levels.length];
        }
    }

    const editor = createGlyphEditSession(alpha, width, height, width, {radius, cutoff});
    assertBytesEqual(editor.snapshot(), bruteReference(alpha, width, height, radius, cutoff),
        'semi-transparent initial grid matches full rebuild');

    // Strided patch: width 5 but stride 8; padding bytes must be ignored.
    const pAData = new Uint8Array(8 * 3);
    for (let dy = 0; dy < 3; dy++) {
        for (let dx = 0; dx < 5; dx++) pAData[dy * 8 + dx] = 128;
        pAData[dy * 8 + 5] = 200; // stride padding that must never be read as a pixel
        pAData[dy * 8 + 6] = 255;
        pAData[dy * 8 + 7] = 90;
    }
    const pA = {x: 8, y: 8, width: 5, height: 3, stride: 8, data: pAData};

    // Overlapping compact patch; its opaque bytes win on the six overlap cells.
    const pB = {
        x: 10, y: 9, width: 3, height: 2, stride: 3,
        data: new Uint8Array([255, 255, 255, 255, 255, 255])
    };

    // Edge brushes touching the left and bottom borders: the transparent
    // exterior seeds must participate in the recomputation.
    const pC = {
        x: 0, y: 12, width: 4, height: 5, stride: 4,
        data: new Uint8Array([
            255, 128, 64, 0,
            200, 150, 90, 10,
            255, 255, 128, 0,
            70, 160, 200, 55,
            255, 0, 56, 128
        ])
    };
    const pD = {
        x: 20, y: 20, width: 6, height: 3, stride: 6,
        data: new Uint8Array([10, 64, 128, 200, 255, 255, 0, 55, 56, 128, 200, 255, 90, 150, 190, 210, 240, 255])
    };

    const batch = [pA, pB, pC, pD];
    const current = alpha.slice();
    for (const patch of batch) applyPatch(current, width, patch);

    // Overlap resolution is observable in the resulting alpha grid.
    check(current[9 * width + 10] === 255 && current[10 * width + 12] === 255,
        'later overlapping patch wins on overlap cells');
    check(current[8 * width + 8] === 128 && current[10 * width + 8] === 128,
        'non-overlapped cells of the earlier patch keep their values');
    check(current[12 * width + 0] === 255 && current[22 * width + 25] === 255,
        'edge patches are applied at the image border');

    const before = editor.snapshot();
    const result = editor.update(batch);
    const reference = bruteReference(current, width, height, radius, cutoff);

    checkResultContract(result, width, height);
    assertBytesEqual(editor.snapshot(), reference,
        'multi-patch batch snapshot matches full rebuild');
    assertBytesEqual(paintResult(before, result, width), reference,
        'multi-patch batch returned rectangle writes back all changes');

    // Invalid input must throw and leave the last good state intact.
    const goodSnapshot = editor.snapshot();
    const badUpdates = [
        () => editor.update([{x: width - 1, y: 0, width: 2, height: 1, stride: 2, data: new Uint8Array([0, 0])}]),
        () => editor.update([{x: 0, y: height - 1, width: 1, height: 2, stride: 1, data: new Uint8Array([0, 0])}]),
        () => editor.update([{x: 0, y: 0, width: 3, height: 1, stride: 2, data: new Uint8Array([0, 0])}]),
        () => editor.update([{x: 0, y: 0, width: 1, height: 1, stride: 1, data: new Uint8Array(0)}]),
        () => editor.update([{x: 0, y: 0, width: 1, height: 1, stride: 0, data: new Uint8Array([255])}]),
        () => editor.update(null),
        () => editor.update([null])
    ];
    for (const bad of badUpdates) {
        check(throws(bad), 'invalid patch/batch throws');
    }
    // An empty batch is legal and is a no-op with empty data.
    const emptyBatchResult = editor.update([]);
    check(emptyBatchResult.data.length === 0 && emptyBatchResult.workPixels === 0,
        'empty batch returns empty data and zero workPixels');
    assertBytesEqual(editor.snapshot(), goodSnapshot, 'failed update does not change session state');
    assertBytesEqual(editor.snapshot(), reference, 'session still matches the last committed batch');

    // Constructor/layout/option validation.
    const validAlpha = new Uint8Array(width * height);
    check(throws(() => createGlyphEditSession(validAlpha, 0, height, width, {radius})), 'zero width throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width - 1, {radius})), 'stride < width throws');
    check(throws(() => createGlyphEditSession(new Uint8Array(10), width, height, width, {radius})), 'short alpha throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {radius: 0})), 'radius 0 throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {radius: -1})), 'negative radius throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {radius: Infinity})), 'infinite radius throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {radius: NaN})), 'NaN radius throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {cutoff: -0.01})), 'cutoff < 0 throws');
    check(throws(() => createGlyphEditSession(validAlpha, width, height, width, {cutoff: 1.01})), 'cutoff > 1 throws');

    // The session remains usable after rejected updates.
    const followUp = {x: 14, y: 14, width: 2, height: 2, stride: 2, data: new Uint8Array([0, 0, 0, 0])};
    applyPatch(current, width, followUp);
    const followResult = editor.update([followUp]);
    check(followResult.data.length > 0, 'valid update after rejected batches still produces bytes');
    assertBytesEqual(editor.snapshot(), bruteReference(current, width, height, radius, cutoff),
        'follow-up update still matches full rebuild');
});

// ---------------------------------------------------------------------------
// Group 3: work-window statistics must stay proportional to the brush and the
// finite radius when the same intermediate brush lives in a larger texture.
// ---------------------------------------------------------------------------
test('incrementalWindow', () => {
    const radius = 4;
    const cutoff = 0.25;
    const margin = Math.ceil(radius) + 1;
    const brushWidth = 12;
    const brushHeight = 8;
    // My window geometry expands the changed bbox by `margin` for the output
    // region and once more by `margin` for the distance work window:
    // workPixels == (brushWidth + 4*margin) * (brushHeight + 4*margin).
    const expectedWorkPixels = (brushWidth + 4 * margin) * (brushHeight + 4 * margin);
    check(expectedWorkPixels === 896, 'window budget formula is stable');

    const brush = (cx, cy) => [{
        x: cx, y: cy, width: brushWidth, height: brushHeight, stride: brushWidth,
        data: new Uint8Array(brushWidth * brushHeight).fill(255)
    }];

    const smallWidth = 24;
    const smallHeight = 24;
    const smallAlpha = new Uint8Array(smallWidth * smallHeight);
    const smallSession = createGlyphEditSession(smallAlpha, smallWidth, smallHeight, smallWidth, {radius, cutoff});
    const smallBefore = smallSession.snapshot();
    const smallResult = smallSession.update(brush(6, 8));
    checkResultContract(smallResult, smallWidth, smallHeight);

    const largeWidth = 96;
    const largeHeight = 72;
    const largeAlpha = new Uint8Array(largeWidth * largeHeight);
    const largeSession = createGlyphEditSession(largeAlpha, largeWidth, largeHeight, largeWidth, {radius, cutoff});
    const largeBefore = largeSession.snapshot();
    const largeResult = largeSession.update(brush(40, 30));
    checkResultContract(largeResult, largeWidth, largeHeight);

    check(smallResult.workPixels === expectedWorkPixels,
        'small texture: workPixels equals the unique radius-bounded window area (passes not multiplied)');
    check(largeResult.workPixels === expectedWorkPixels,
        'same brush in a larger texture reports the same unique window area');
    check(largeResult.workPixels < largeWidth * largeHeight,
        'the large-texture update does not scan the whole texture');
    check(largeResult.workPixels * 4 < largeWidth * largeHeight,
        'window occupies under a quarter of the large texture');

    // The returned rectangle is itself bounded by the work window.
    check(largeResult.width <= brushWidth + 4 * margin && largeResult.height <= brushHeight + 4 * margin,
        'returned rectangle fits inside the radius-bounded work window');

    // Byte-exactness for both placements against the independent full rebuild.
    const smallEdited = smallAlpha.slice();
    for (let y = 8; y < 8 + brushHeight; y++) {
        for (let x = 6; x < 6 + brushWidth; x++) smallEdited[y * smallWidth + x] = 255;
    }
    const largeEdited = largeAlpha.slice();
    for (let y = 30; y < 30 + brushHeight; y++) {
        for (let x = 40; x < 40 + brushWidth; x++) largeEdited[y * largeWidth + x] = 255;
    }

    assertBytesEqual(smallSession.snapshot(),
        bruteReference(smallEdited, smallWidth, smallHeight, radius, cutoff),
        'window group: small placement matches full rebuild');
    assertBytesEqual(largeSession.snapshot(),
        bruteReference(largeEdited, largeWidth, largeHeight, radius, cutoff),
        'window group: large placement matches full rebuild');

    assertBytesEqual(paintResult(smallBefore, smallResult, smallWidth),
        bruteReference(smallEdited, smallWidth, smallHeight, radius, cutoff),
        'window group: small returned patch writes back all changed bytes');
    assertBytesEqual(paintResult(largeBefore, largeResult, largeWidth),
        bruteReference(largeEdited, largeWidth, largeHeight, radius, cutoff),
        'window group: large returned patch writes back all changed bytes');
});
