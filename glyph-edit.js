// Canvas-independent raw-alpha distance encoding and reusable incremental edit
// session for fixed-size glyph alpha textures.
//
// The distance encoding here is the same one TinySDF#draw uses: anti-aliased
// alpha is converted through a gamma-corrected signed squared-distance table,
// two Felzenszwalb/Huttenlocher squared distance transforms (outside and
// inside the ink) are combined into a signed distance, and the result is
// mapped to a byte over [radius * cutoff, radius * (1 - cutoff)].
//
// The session keeps the current compact alpha grid and the full encoded SDF
// snapshot. An update only re-runs the distance transform over a work window
// that is the edited footprint expanded by the finite radius margin; the
// returned rectangle covers every encoded byte that changed.

const INF = 1e20;

// lookup table for gamma-corrected, signed squared alpha distance values
const alphaTable = new Float64Array(256);
for (let i = 0; i < 256; i++) {
    const d = 0.5 - Math.pow(i / 255, 1 / 2.2);
    alphaTable[i] = d * Math.abs(d);
}
alphaTable[255] = -INF;

// 2D Euclidean squared distance transform by Felzenszwalb & Huttenlocher
// https://cs.brown.edu/~pff/papers/dt-final.pdf
function edt(data, x0, y0, width, height, gridSize, f, v, z, skipCols = 0) {
    for (let x = x0 + skipCols; x < x0 + width - skipCols; x++) {
        edt1d(data, y0 * gridSize + x, gridSize, height, f, v, z);
    }
    for (let y = y0; y < y0 + height; y++) {
        edt1d(data, y * gridSize + x0, 1, width, f, v, z);
    }
}

// 1D squared distance transform
function edt1d(grid, offset, stride, length, f, v, z) {
    v[0] = 0;
    z[0] = -INF;
    z[1] = INF;
    f[0] = grid[offset];

    for (let q = 1, k = 0; q < length; q++) {
        const fq = f[q] = grid[offset + q * stride];
        const q2 = q * q;
        let s;
        do {
            const r = v[k];
            s = (fq - f[r] + q2 - r * r) / (q - r) / 2;
        } while (s <= z[k] && --k > -1);

        k++;
        v[k] = q;
        z[k] = s;
        z[k + 1] = INF;
    }

    for (let q = 0, k = 0; q < length; q++) {
        while (z[k + 1] < q) k++;
        const r = v[k];
        const qr = q - r;
        grid[offset + q * stride] = f[r] + qr * qr;
    }
}

function toByte(value) {
    const n = typeof value === 'number' ? value : Number(value);
    if (!Number.isFinite(n)) return 0;
    if (n <= 0) return 0;
    if (n >= 255) return 255;
    return n | 0;
}

function isNonNegativeInt(value) {
    return Number.isInteger(value) && value >= 0;
}

function isPositiveInt(value) {
    return Number.isInteger(value) && value > 0;
}

function validateLayout(width, height, stride, alpha) {
    if (!isPositiveInt(width) || !isPositiveInt(height)) {
        throw new TypeError('width and height must be positive integers');
    }
    if (!isPositiveInt(stride) || stride < width) {
        throw new TypeError('stride must be a positive integer >= width');
    }
    if (alpha === null || typeof alpha !== 'object' || typeof alpha.length !== 'number') {
        throw new TypeError('alpha must be an array of bytes with a length');
    }
    const required = (height - 1) * stride + width;
    if (alpha.length < required) {
        throw new RangeError(`alpha length ${alpha.length} is smaller than layout requires (${required})`);
    }
}

function validateOptions(options) {
    const opts = options || {};
    const {radius = 8, cutoff = 0.25} = opts;
    if (typeof radius !== 'number' || !Number.isFinite(radius) || radius <= 0) {
        throw new RangeError('radius must be a finite positive number');
    }
    if (typeof cutoff !== 'number' || !Number.isFinite(cutoff) || cutoff < 0 || cutoff > 1) {
        throw new RangeError('cutoff must be a number in the range [0, 1]');
    }
    return {radius, cutoff};
}

// Encode one rectangular window of the raw alpha source into SDF bytes.
//
// The window is given in source alpha coordinates by (x0, y0, width, height).
// Source cells outside [0, srcWidth) x [0, srcHeight) are treated as fully
// transparent, so the transparent exterior participates as inner-distance
// seeds exactly like the padding/buffer region of TinySDF#draw.
//
// Returns a compact Uint8ClampedArray of width * height encoded bytes for the
// window. The distance transform is run once per grid; the outer and inner
// passes share scratch arrays but each window cell is counted once by the
// caller via width * height.
function encodeWindow(alpha, srcWidth, srcHeight, srcStride, x0, y0, width, height, radius, cutoff) {
    const len = width * height;
    const gridOuter = new Float64Array(len);
    const gridInner = new Float64Array(len);
    gridOuter.fill(INF); // no outside-ink seeds yet
    gridInner.fill(0);    // every transparent cell is an inside seed with cost 0

    for (let ly = 0; ly < height; ly++) {
        const sy = y0 + ly;
        const rowOffset = ly * width;
        const rowInImage = sy >= 0 && sy < srcHeight;
        for (let lx = 0; lx < width; lx++) {
            const sx = x0 + lx;
            if (!rowInImage || sx < 0 || sx >= srcWidth) continue; // outside image: transparent defaults
            const a = alpha[sy * srcStride + sx];
            if (a === 0) continue; // empty pixel: outer stays INF, inner stays 0
            const j = rowOffset + lx;
            const t = alphaTable[a];
            gridOuter[j] = Math.max(0, t);
            gridInner[j] = Math.max(0, -t);
        }
    }

    const scratch = Math.max(width, height);
    const f = new Float64Array(scratch);
    const z = new Float64Array(scratch + 1);
    const v = new Int32Array(scratch);

    edt(gridOuter, 0, 0, width, height, width, f, v, z);
    edt(gridInner, 0, 0, width, height, width, f, v, z);

    const scale = 255 / radius;
    const base = 255 * (1 - cutoff);
    const data = new Uint8ClampedArray(len);
    for (let i = 0; i < len; i++) {
        const d = Math.sqrt(gridOuter[i]) - Math.sqrt(gridInner[i]);
        data[i] = base - scale * d;
    }
    return data;
}

// Canvas-independent raw alpha entry: encode a width x height alpha grid
// (rows may be strided by `stride`) into a compact width x height SDF byte
// grid using the same distance encoding as TinySDF#draw. Cells outside the
// supplied grid are not part of the transform domain; callers that need the
// transparent exterior as seeds (the edit session) use encodeFullSdf below.
export function encodeAlpha(alpha, width, height, stride, options = {}) {
    validateLayout(width, height, stride, alpha);
    const {radius, cutoff} = validateOptions(options);
    return encodeWindow(alpha, width, height, stride, 0, 0, width, height, radius, cutoff);
}

// Full-session build: the image plus a one-pixel transparent ring is the
// distance domain, so pixels touching the texture edge see the transparent
// exterior seeds (the same role the buffer margin plays inside TinySDF#draw).
// The returned array is the compact width x height inner grid.
function encodeFullSdf(alpha, width, height, stride, options) {
    const {radius, cutoff} = validateOptions(options);
    const ringWidth = width + 2;
    const ringHeight = height + 2;
    const ring = encodeWindow(
        alpha, width, height, stride,
        -1, -1, ringWidth, ringHeight,
        radius, cutoff
    );

    const result = new Uint8ClampedArray(width * height);
    for (let y = 0; y < height; y++) {
        const ringRow = (y + 1) * ringWidth + 1;
        result.set(ring.subarray(ringRow, ringRow + width), y * width);
    }
    return result;
}

const EMPTY_DATA = new Uint8ClampedArray(0);

function emptyUpdate(workPixels) {
    return {x: 0, y: 0, width: 0, height: 0, data: EMPTY_DATA, workPixels};
}

function validatePatch(patch, imageWidth, imageHeight) {
    if (patch === null || typeof patch !== 'object') {
        throw new TypeError('each patch must be an object with x, y, width, height, stride and data');
    }
    const {x, y, width: patchWidth, height: patchHeight, stride: patchStride, data} = patch;
    if (!isNonNegativeInt(x) || !isNonNegativeInt(y)) {
        throw new RangeError('patch x and y must be non-negative integers');
    }
    if (!isPositiveInt(patchWidth) || !isPositiveInt(patchHeight)) {
        throw new RangeError('patch width and height must be positive integers');
    }
    if (!isPositiveInt(patchStride) || patchStride < patchWidth) {
        throw new RangeError('patch stride must be a positive integer >= patch width');
    }
    if (x + patchWidth > imageWidth || y + patchHeight > imageHeight) {
        throw new RangeError('patch rectangle extends outside the image');
    }
    if (data === null || typeof data !== 'object' || typeof data.length !== 'number') {
        throw new TypeError('patch data must be an array of bytes with a length');
    }
    const required = (patchHeight - 1) * patchStride + patchWidth;
    if (data.length < required) {
        throw new RangeError(`patch data length ${data.length} is smaller than its layout requires (${required})`);
    }
}

// Create a reusable edit session for a fixed-size alpha texture.
//
// `alpha` is the raw coverage grid (row stride in bytes per row), independent
// of any Canvas. The session owns a compact copy and produces SDF bytes with
// the same radius/cutoff encoding as TinySDF#draw.
export function createGlyphEditSession(alpha, width, height, stride, options = {}) {
    validateLayout(width, height, stride, alpha);
    const {radius, cutoff} = validateOptions(options);

    const imageWidth = width;
    const imageHeight = height;

    // Compact internal alpha grid: one byte per pixel, rows tightly packed.
    const currentAlpha = new Uint8Array(imageWidth * imageHeight);
    for (let y = 0; y < imageHeight; y++) {
        const sourceRow = y * stride;
        const targetRow = y * imageWidth;
        for (let x = 0; x < imageWidth; x++) {
            currentAlpha[targetRow + x] = toByte(alpha[sourceRow + x]);
        }
    }

    // Current full encoded SDF; snapshot() hands out a copy. The transparent
    // exterior ring participates in this full rebuild.
    let currentSdf = encodeFullSdf(currentAlpha, imageWidth, imageHeight, imageWidth, {radius, cutoff});

    function update(patches) {
        if (!Array.isArray(patches)) {
            throw new TypeError('update(patches) expects an array of patch objects');
        }
        const list = patches;

        // Validate the whole batch before touching session state so an invalid
        // update leaves the previous alpha and SDF untouched.
        for (const patch of list) {
            validatePatch(patch, imageWidth, imageHeight);
        }
        if (list.length === 0) return emptyUpdate(0);

        // Apply patches in order; overlapping cells are resolved by the later
        // patch. Record the value of every touched cell at its first touch in
        // this batch so a batch that ends up restoring the original alpha is
        // detected as a no-op.
        const previousValues = new Map();
        for (const patch of list) {
            const {x, y, width: patchWidth, height: patchHeight, stride: patchStride, data} = patch;
            for (let dy = 0; dy < patchHeight; dy++) {
                const targetRow = (y + dy) * imageWidth + x;
                const sourceRow = dy * patchStride;
                for (let dx = 0; dx < patchWidth; dx++) {
                    const index = targetRow + dx;
                    if (!previousValues.has(index)) previousValues.set(index, currentAlpha[index]);
                    currentAlpha[index] = toByte(data[sourceRow + dx]);
                }
            }
        }

        // Bounding box of cells whose final alpha actually differs from the
        // state at the start of the batch.
        let changedX0 = imageWidth;
        let changedY0 = imageHeight;
        let changedX1 = -1;
        let changedY1 = -1;
        let changedCount = 0;
        for (const [index, previous] of previousValues) {
            if (currentAlpha[index] === previous) continue;
            changedCount++;
            const cx = index % imageWidth;
            const cy = (index / imageWidth) | 0;
            if (cx < changedX0) changedX0 = cx;
            if (cx > changedX1) changedX1 = cx;
            if (cy < changedY0) changedY0 = cy;
            if (cy > changedY1) changedY1 = cy;
        }

        if (changedCount === 0) {
            // Every touched cell ended at its previous value: no distance
            // pixels need recomputing and no encoded byte can change.
            return emptyUpdate(0);
        }

        // The encoded byte range spans at most `radius` pixels of signed
        // distance, so propagation of an edit is bounded by the radius. The
        // output region is the changed bbox expanded by one radius margin; the
        // distance work window expands once more by the same margin so every
        // seed that can influence an output pixel in the output region is
        // inside the window. Both rectangles are integer pixel rectangles and
        // scale with the edit, never with the whole texture.
        const margin = Math.ceil(radius) + 1;

        const outputX0 = Math.max(0, changedX0 - margin);
        const outputY0 = Math.max(0, changedY0 - margin);
        const outputX1 = Math.min(imageWidth - 1, changedX1 + margin);
        const outputY1 = Math.min(imageHeight - 1, changedY1 + margin);
        const outputWidth = outputX1 - outputX0 + 1;
        const outputHeight = outputY1 - outputY0 + 1;

        // Work window is allowed to extend past the image; those cells are the
        // transparent exterior seeds.
        const workX0 = outputX0 - margin;
        const workY0 = outputY0 - margin;
        const workWidth = outputWidth + margin * 2;
        const workHeight = outputHeight + margin * 2;
        const workPixels = workWidth * workHeight;

        const workSdf = encodeWindow(
            currentAlpha, imageWidth, imageHeight, imageWidth,
            workX0, workY0, workWidth, workHeight,
            radius, cutoff
        );

        // The output region sits `margin` cells inside the work window.
        const workOriginX = outputX0 - workX0; // === margin
        const workOriginY = outputY0 - workY0; // === margin

        // Commit the recomputed output region into the current full SDF and
        // find the tight rectangle covering every changed encoded byte.
        let diffX0 = outputWidth;
        let diffY0 = outputHeight;
        let diffX1 = -1;
        let diffY1 = -1;
        for (let ly = 0; ly < outputHeight; ly++) {
            const workRow = (ly + workOriginY) * workWidth + workOriginX;
            const sdfRow = (outputY0 + ly) * imageWidth + outputX0;
            for (let lx = 0; lx < outputWidth; lx++) {
                const newValue = workSdf[workRow + lx];
                const index = sdfRow + lx;
                if (currentSdf[index] !== newValue) {
                    if (lx < diffX0) diffX0 = lx;
                    if (lx > diffX1) diffX1 = lx;
                    if (ly < diffY0) diffY0 = ly;
                    if (ly > diffY1) diffY1 = ly;
                }
                currentSdf[index] = newValue;
            }
        }

        if (diffX1 < 0) {
            // Alpha changed but every encoded byte is identical.
            return {x: 0, y: 0, width: 0, height: 0, data: EMPTY_DATA, workPixels};
        }

        const resultX = outputX0 + diffX0;
        const resultY = outputY0 + diffY0;
        const resultWidth = diffX1 - diffX0 + 1;
        const resultHeight = diffY1 - diffY0 + 1;
        const data = new Uint8ClampedArray(resultWidth * resultHeight);
        for (let ly = 0; ly < resultHeight; ly++) {
            const workIndex = (diffY0 + ly + workOriginY) * workWidth + (diffX0 + workOriginX);
            data.set(workSdf.subarray(workIndex, workIndex + resultWidth), ly * resultWidth);
        }

        return {
            x: resultX,
            y: resultY,
            width: resultWidth,
            height: resultHeight,
            data,
            workPixels
        };
    }

    return {
        width: imageWidth,
        height: imageHeight,
        radius,
        cutoff,
        snapshot() {
            return new Uint8ClampedArray(currentSdf);
        },
        update
    };
}
