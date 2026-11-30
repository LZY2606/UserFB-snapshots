import {edt, seedAlphaGrids} from './sdf-core.js';

const MAX_DIM = 65535; // EDT scratch indices are 16-bit, matching TinySDF grids

function isByteArray(value) {
    return value instanceof Uint8Array || value instanceof Uint8ClampedArray;
}

function isPositiveInt(value) {
    return Number.isInteger(value) && value > 0;
}

// validate the texture layout and encoding options; anything invalid throws
// before any session state exists
function validateLayout(alpha, width, height, stride, options) {
    if (!isByteArray(alpha)) throw new TypeError('alpha must be a Uint8Array or Uint8ClampedArray');
    if (!isPositiveInt(width) || !isPositiveInt(height) || width > MAX_DIM || height > MAX_DIM) {
        throw new RangeError('width and height must be positive integers no greater than 65535');
    }
    if (!Number.isInteger(stride) || stride < width) {
        throw new RangeError('stride must be an integer no smaller than width');
    }
    const needed = height * stride;
    if (!Number.isSafeInteger(needed) || alpha.length < needed) {
        throw new RangeError('alpha data is too small for the given width, height and stride');
    }
    if (!options || typeof options !== 'object') {
        throw new TypeError('options {radius, cutoff} are required');
    }
    const {radius, cutoff} = options;
    if (typeof radius !== 'number' || !Number.isFinite(radius) || radius <= 0) {
        throw new RangeError('radius must be a finite positive number');
    }
    if (typeof cutoff !== 'number' || !Number.isFinite(cutoff) || cutoff < 0 || cutoff > 1) {
        throw new RangeError('cutoff must be a finite number in the [0, 1] range');
    }
}

// validate a batch; throws before any session state is mutated
function validatePatches(patches, width, height) {
    if (!Array.isArray(patches)) throw new TypeError('patches must be an array');
    for (const patch of patches) {
        if (!patch || typeof patch !== 'object') throw new TypeError('each patch must be an object');
        const {x, y, width: pw, height: ph, data, stride: ps} = patch;
        if (!Number.isInteger(x) || !Number.isInteger(y) || x < 0 || y < 0) {
            throw new RangeError('patch x and y must be non-negative integers');
        }
        if (!isPositiveInt(pw) || !isPositiveInt(ph)) {
            throw new RangeError('patch width and height must be positive integers');
        }
        if (x + pw > width || y + ph > height) {
            throw new RangeError('patch extends outside the texture');
        }
        if (!Number.isInteger(ps) || ps < pw) {
            throw new RangeError('patch stride must be an integer no smaller than its width');
        }
        if (!isByteArray(data)) {
            throw new TypeError('patch data must be a Uint8Array or Uint8ClampedArray');
        }
        const needed = (ph - 1) * ps + pw;
        if (!Number.isSafeInteger(needed) || data.length < needed) {
            throw new RangeError('patch data is too small for its width, height and stride');
        }
    }
}

// re-encode one window of the texture through the same distance pipeline used
// by a full rebuild. The window is clamped to the texture, so the EDT border
// coincides with the texture edge: pixels beyond it are the transparent seeds
// that also define distances in a full-grid encoding.
function encodeWindow(coverage, width, wx, wy, ww, wh, radius, cutoff, scratch) {
    const len = ww * wh;
    if (scratch.outer.length < len) {
        scratch.outer = new Float64Array(len);
        scratch.inner = new Float64Array(len);
    }
    const {outer, inner} = scratch;
    const sub = scratch.sub.length >= len ? scratch.sub : (scratch.sub = new Uint8ClampedArray(len));

    for (let y = 0; y < wh; y++) {
        const src = (wy + y) * width + wx;
        sub.set(coverage.subarray(src, src + ww), y * ww);
    }

    seedAlphaGrids(sub, ww, wh, ww, outer, inner);

    const maxDim = Math.max(ww, wh);
    if (scratch.f.length < maxDim) {
        scratch.f = new Float64Array(maxDim);
        scratch.z = new Float64Array(maxDim + 1);
        scratch.v = new Uint16Array(maxDim);
    }
    edt(outer, 0, 0, ww, wh, ww, scratch.f, scratch.v, scratch.z);
    edt(inner, 0, 0, ww, wh, ww, scratch.f, scratch.v, scratch.z);

    const out = scratch.out.length >= len ? scratch.out : (scratch.out = new Uint8ClampedArray(len));
    const scale = 255 / radius;
    const base = 255 * (1 - cutoff);
    for (let i = 0; i < len; i++) {
        const d = Math.sqrt(outer[i]) - Math.sqrt(inner[i]);
        out[i] = base - scale * d;
    }
    return out;
}

export function createGlyphEditSession(alpha, width, height, stride, options = {}) {
    validateLayout(alpha, width, height, stride, options);
    const {radius, cutoff} = options;

    // compact working copy of the coverage grid and its encoded SDF bytes
    const coverage = new Uint8ClampedArray(width * height);
    for (let y = 0; y < height; y++) {
        const src = y * stride;
        coverage.set(alpha.subarray(src, src + width), y * width);
    }

    const scratch = {
        outer: new Float64Array(0),
        inner: new Float64Array(0),
        sub: new Uint8ClampedArray(0),
        out: new Uint8ClampedArray(0),
        f: new Float64Array(0),
        z: new Float64Array(0),
        v: new Uint16Array(0)
    };

    // initial encoding is a full-window run of the same incremental pipeline,
    // so the first snapshot already matches a complete rebuild byte for byte
    let sdf = encodeWindow(coverage, width, 0, 0, width, height, radius, cutoff, scratch).slice();

    // pixels farther than the encoded radius from a change stay in the clamped
    // byte range; one extra pixel covers fractional radii and rounding edges
    const reach = Math.ceil(radius) + 1;

    const emptyResult = () => ({
        x: 0,
        y: 0,
        width: 0,
        height: 0,
        data: new Uint8ClampedArray(0),
        workPixels: 0
    });

    return {
        snapshot() {
            return sdf.slice();
        },

        update(patches) {
            // validate everything first; an illegal batch must not touch state
            validatePatches(patches, width, height);
            if (patches.length === 0) return emptyResult();

            // union rectangle of the batch, used both to apply the patches and
            // to limit the change scan to brush-covered pixels
            let ux0 = width, uy0 = height, ux1 = 0, uy1 = 0;
            for (const {x, y, width: pw, height: ph} of patches) {
                if (x < ux0) ux0 = x;
                if (y < uy0) uy0 = y;
                if (x + pw > ux1) ux1 = x + pw;
                if (y + ph > uy1) uy1 = y + ph;
            }
            const uw = ux1 - ux0;
            const uh = uy1 - uy0;

            // keep the pre-edit coverage of the union so real changes can be told
            // apart from patches that rewrite the same values
            const oldUnion = new Uint8ClampedArray(uw * uh);
            for (let y = 0; y < uh; y++) {
                const src = (uy0 + y) * width + ux0;
                oldUnion.set(coverage.subarray(src, src + uw), y * uw);
            }

            // overlapping patches: later patches overwrite earlier ones
            for (const {x, y, width: pw, height: ph, data, stride: ps} of patches) {
                for (let row = 0; row < ph; row++) {
                    const src = row * ps;
                    const dst = (y + row) * width + x;
                    coverage.set(data.subarray(src, src + pw), dst);
                }
            }

            // bounding box of the coverage pixels that actually changed
            let cx0 = width, cy0 = height, cx1 = -1, cy1 = -1;
            for (let y = 0; y < uh; y++) {
                const row = (uy0 + y) * width;
                for (let x = 0; x < uw; x++) {
                    if (coverage[row + ux0 + x] !== oldUnion[y * uw + x]) {
                        if (ux0 + x < cx0) cx0 = ux0 + x;
                        if (uy0 + y < cy0) cy0 = uy0 + y;
                        if (ux0 + x + 1 > cx1) cx1 = ux0 + x + 1;
                        if (uy0 + y + 1 > cy1) cy1 = uy0 + y + 1;
                    }
                }
            }
            if (cx1 < 0) return emptyResult(); // no coverage byte actually changed

            // eligibility region E: only these encoded bytes can differ from a
            // full rebuild, so the byte diff and the returned rectangle stay in it
            const ex0 = Math.max(0, cx0 - reach);
            const ey0 = Math.max(0, cy0 - reach);
            const ex1 = Math.min(width, cx1 + reach);
            const ey1 = Math.min(height, cy1 + reach);

            // compute window W: E grown by another `reach` halo, so every seed
            // that can determine an eligible pixel is inside the window. Targets
            // on the clamped byte range are insensitive to seeds cut at the border.
            // Clamping W to the texture keeps the transparent out-of-bounds seeds
            // part of the distance definition exactly as in a full rebuild.
            const wx = Math.max(0, ex0 - reach);
            const wy = Math.max(0, ey0 - reach);
            const ww = Math.min(width, ex1 + reach) - wx;
            const wh = Math.min(height, ey1 + reach) - wy;

            // re-encode just the window; `out` is scratch memory, so the current
            // sdf stays untouched until the byte diff proves which bytes moved
            const out = encodeWindow(coverage, width, wx, wy, ww, wh, radius, cutoff, scratch);

            // tight bounding box of the changed bytes in texture coordinates,
            // scanned only over the eligibility region E
            let ox0 = width, oy0 = height, ox1 = -1, oy1 = -1;
            for (let y = ey0; y < ey1; y++) {
                const row = y * width;
                const ly = y - wy;
                for (let x = ex0; x < ex1; x++) {
                    if (out[ly * ww + (x - wx)] !== sdf[row + x]) {
                        if (x < ox0) ox0 = x;
                        if (y < oy0) oy0 = y;
                        if (x + 1 > ox1) ox1 = x + 1;
                        if (y + 1 > oy1) oy1 = y + 1;
                    }
                }
            }
            if (ox1 < 0) {
                // coverage changed but no encoded byte did: report the distance
                // work actually performed, with an empty write-back rectangle
                return {x: 0, y: 0, width: 0, height: 0, data: new Uint8ClampedArray(0), workPixels: ww * wh};
            }

            // write back only the changed bytes of the session texture
            const rx = ox0;
            const ry = oy0;
            const rw = ox1 - ox0;
            const rh = oy1 - oy0;
            const data = new Uint8ClampedArray(rw * rh);
            for (let y = 0; y < rh; y++) {
                const src = (ry + y - wy) * ww + (rx - wx);
                const dst = (ry + y) * width + rx;
                data.set(out.subarray(src, src + rw), y * rw);
                sdf.set(out.subarray(src, src + rw), dst);
            }

            return {
                x: rx,
                y: ry,
                width: rw,
                height: rh,
                data,
                workPixels: ww * wh
            };
        }
    };
}
