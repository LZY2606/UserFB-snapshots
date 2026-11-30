const INF = 1e20;

// lookup table for gamma-corrected, signed squared alpha distance values
const alphaTable = new Float64Array(256);
for (let i = 0; i < 256; i++) {
    const d = 0.5 - Math.pow(i / 255, 1 / 2.2);
    alphaTable[i] = d * Math.abs(d);
}
alphaTable[255] = -INF;

// raw alpha entry point of the distance encoding, independent of Canvas:
// given a compact grid of coverage values, produce the encoded SDF bytes using
// the exact same seed convention, EDT and byte encoding as TinySDF.draw().
// Pixels outside the grid participate as transparent seeds.
export function encodeAlphaSDF(alpha, width, height, stride, radius, cutoff) {
    const len = width * height;
    const gridOuter = new Float64Array(len);
    const gridInner = new Float64Array(len);

    // default: outside the glyph (INF distance) for outer, inside (0 distance) for inner
    gridOuter.fill(INF);

    // for anti-aliased pixels, treat partial coverage as a distance approximation:
    // a fully covered pixel gets 0 outer / INF inner; a partial pixel gets a small
    // non-zero outer or inner distance based on how far its coverage deviates from 0.5
    for (let y = 0; y < height; y++) {
        const row = y * stride;
        let j = y * width;
        for (let x = 0; x < width; x++, j++) {
            const a = alpha[row + x]; // alpha value
            if (a === 0) continue; // empty pixels
            const t = alphaTable[a];
            gridOuter[j] = Math.max(0, t);
            gridInner[j] = Math.max(0, -t);
        }
    }

    // transform the full grid so both passes can reach the transparent seeds
    // beyond every edge of the bitmap
    const maxDim = Math.max(width, height);
    const f = new Float64Array(maxDim);
    const z = new Float64Array(maxDim + 1);
    const v = new Uint16Array(maxDim);
    edt(gridOuter, 0, 0, width, height, width, f, v, z);
    edt(gridInner, 0, 0, width, height, width, f, v, z);

    // encode signed distance as a byte: inside the glyph maps to high values, outside to low,
    // with the edge gradient spanning [-radius * cutoff, radius * (1 - cutoff)] pixels around the edge;
    // Uint8ClampedArray rounds and clamps beyond that
    const data = new Uint8ClampedArray(len);
    const scale = 255 / radius;
    const base = 255 * (1 - cutoff);
    for (let i = 0; i < len; i++) {
        const d = Math.sqrt(gridOuter[i]) - Math.sqrt(gridInner[i]);
        data[i] = base - scale * d;
    }

    return data;
}

// seed the two squared-distance grids from a compact alpha grid
export function seedAlphaGrids(alpha, width, height, stride, gridOuter, gridInner) {
    gridOuter.fill(INF, 0, width * height);
    gridInner.fill(0, 0, width * height);
    for (let y = 0; y < height; y++) {
        const row = y * stride;
        let j = y * width;
        for (let x = 0; x < width; x++, j++) {
            const a = alpha[row + x];
            if (a === 0) continue;
            const t = alphaTable[a];
            gridOuter[j] = Math.max(0, t);
            gridInner[j] = Math.max(0, -t);
        }
    }
}

// 2D Euclidean squared distance transform by Felzenszwalb & Huttenlocher https://cs.brown.edu/~pff/papers/dt-final.pdf
export function edt(data, x0, y0, width, height, gridSize, f, v, z, skipCols = 0) {
    for (let x = x0 + skipCols; x < x0 + width - skipCols; x++) edt1d(data, y0 * gridSize + x, gridSize, height, f, v, z);
    for (let y = y0; y < y0 + height; y++) edt1d(data, y * gridSize + x0, 1, width, f, v, z);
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
