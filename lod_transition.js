// Group LOD transition for MARTINI.
//
// Given a non-overlapping group of square terrain tiles on one integer
// lattice, build a seamless transition between two endpoint configurations
// A and B. Each endpoint is triangulated with MARTINI's RTIN rule under its
// own maxError; shared edges are then made identical between neighbours by
// adding the minimum RTIN-required splits, and one common refinement is
// derived from both finalized partitions so the whole piecewise-linear
// surface can be interpolated per vertex for any u in [0, 1] without ever
// cracking. No skirts are used: border edges without a neighbour are never
// refined beyond what the endpoint itself selected.

const SIDES = ['S', 'T', 'W', 'E'];
// (delta i, delta j) of the neighbour touching a side, and the neighbour's
// side that touches back.
const SIDE_NEIGHBOUR = {
    E: [1, 0, 'W'],
    W: [-1, 0, 'E'],
    T: [0, 1, 'S'],
    S: [0, -1, 'T'],
};

function pointKey(X, Y) {
    return `${X},${Y}`;
}

function finiteNumber(value, name) {
    if (typeof value !== 'number' || !Number.isFinite(value)) {
        throw new Error(`Expected ${name} to be a finite number, got ${value}.`);
    }
    return value;
}

function nonNegativeFinite(value, name) {
    finiteNumber(value, name);
    if (value < 0) throw new Error(`Expected ${name} to be non-negative, got ${value}.`);
    return value;
}

function isGridSize(n) {
    return Number.isInteger(n) && n >= 3 && ((n - 1) & (n - 2)) === 0;
}

// Resolve and validate the whole group description.
function resolveTiles(tiles) {
    if (!Array.isArray(tiles) || tiles.length === 0) {
        throw new Error('Expected a non-empty array of tiles.');
    }
    let gridSize = null;
    const resolved = [];

    for (const tile of tiles) {
        if (!tile || typeof tile !== 'object') throw new Error('Each tile must be an object.');
        const {i, j} = tile;
        finiteNumber(i, 'tile coordinate i');
        finiteNumber(j, 'tile coordinate j');
        if (!Number.isInteger(i) || !Number.isInteger(j)) {
            throw new Error(`Tile coordinates must be integers, got (${i}, ${j}).`);
        }

        const resolveEndpoint = (name) => {
            const endpoint = tile[name];
            if (!endpoint || typeof endpoint !== 'object') {
                throw new Error(`Tile (${i}, ${j}) is missing endpoint ${name}.`);
            }
            const terrain = endpoint.terrain ?? tile.terrain;
            if (!terrain || typeof terrain.length !== 'number') {
                throw new Error(
                    `Tile (${i}, ${j}) endpoint ${name} has no terrain ` +
                    '(provide endpoint.terrain or a shared tile.terrain).');
            }
            const maxError = nonNegativeFinite(
                endpoint.maxError, `maxError of tile (${i}, ${j}) endpoint ${name}`);
            return {terrain, maxError};
        };
        const A = resolveEndpoint('A');
        const B = resolveEndpoint('B');

        const n = Math.sqrt(A.terrain.length);
        if (!isGridSize(n) || A.terrain.length !== B.terrain.length ||
            (tile.terrain && tile.terrain.length !== A.terrain.length)) {
            throw new Error(
                `Tile (${i}, ${j}) terrain must be a shared (2^k+1)^2 sample grid ` +
                `with k >= 1; got lengths A=${A.terrain.length}, B=${B.terrain.length}.`);
        }
        if (gridSize === null) gridSize = n;
        else if (n !== gridSize) {
            throw new Error(`All tiles must use the same sample size, got ${n} and ${gridSize}.`);
        }
        for (const [name, spec] of [['A', A], ['B', B]]) {
            for (let p = 0; p < spec.terrain.length; p++) {
                finiteNumber(spec.terrain[p], `tile (${i}, ${j}) endpoint ${name} terrain[${p}]`);
            }
        }
        resolved.push({i, j, A, B});
    }

    // Equal-width integer cells: any overlap would repeat the same cell origin.
    const tileSize = gridSize - 1;
    const cells = new Set();
    for (const t of resolved) {
        const cell = `${t.i * tileSize},${t.j * tileSize}`;
        if (cells.has(cell)) throw new Error(`Tiles overlap at cell (${t.i}, ${t.j}).`);
        cells.add(cell);
    }
    return {tiles: resolved, gridSize};
}

// Samples shared along full edges and common corner points must be exactly
// equal between neighbours, checked per endpoint before anything is built.
function validateSharedSamples(tiles, gridSize, endpointName) {
    const n = gridSize;
    const byId = new Map(tiles.map(t => [`${t.i},${t.j}`, t]));
    const h = (t, x, y) => t[endpointName].terrain[y * n + x];

    for (const t of tiles) {
        const east = byId.get(`${t.i + 1},${t.j}`);
        if (east) {
            for (let y = 0; y < n; y++) {
                if (h(t, n - 1, y) !== h(east, 0, y)) {
                    throw new Error(
                        `Shared samples differ on the edge (${t.i}, ${t.j})|(${east.i}, ${east.j}) ` +
                        `at local y=${y}, endpoint ${endpointName}: ` +
                        `${h(t, n - 1, y)} != ${h(east, 0, y)}.`);
                }
            }
        }
        const north = byId.get(`${t.i},${t.j + 1}`);
        if (north) {
            for (let x = 0; x < n; x++) {
                if (h(t, x, n - 1) !== h(north, x, 0)) {
                    throw new Error(
                        `Shared samples differ on the edge (${t.i}, ${t.j})|(${north.i}, ${north.j}) ` +
                        `at local x=${x}, endpoint ${endpointName}.`);
                }
            }
        }
        const corner = byId.get(`${t.i + 1},${t.j + 1}`);
        if (corner && h(t, n - 1, n - 1) !== h(corner, 0, 0)) {
            throw new Error(
                `Shared corner sample differs between (${t.i}, ${t.j}) and ` +
                `(${corner.i}, ${corner.j}), endpoint ${endpointName}.`);
        }
    }
}

// All RTIN work for one endpoint: per-tile selection, seam reconciliation,
// leaf enumeration and global lattice bookkeeping.
class EndpointBuilder {
    constructor(martini, specs, endpointName) {
        this.martini = martini;
        this.size = martini.gridSize;
        this.name = endpointName;
        this.parts = specs.map(spec => {
            // Take ownership: later mutation of caller arrays must not affect
            // a transition already produced.
            const terrain = Float32Array.from(spec[endpointName].terrain);
            const tile = martini.createTile(terrain);
            const mesh = tile.getMesh(spec[endpointName].maxError);
            const refined = new Uint8Array(this.size * this.size);
            for (let p = 0; p < mesh.vertices.length; p += 2) {
                refined[mesh.vertices[p + 1] * this.size + mesh.vertices[p]] = 1;
            }
            return {
                i: spec.i,
                j: spec.j,
                terrain,
                maxError: spec[endpointName].maxError,
                refined,
                leaves: [],
            };
        });
        this._indexById = new Map(this.parts.map((p, idx) => [`${p.i},${p.j}`, idx]));
    }

    // Minimum conforming RTIN fix: enumerate the current leaf mesh and split
    // (at its hypotenuse midpoint) every leaf whose edge carries a used vertex
    // in its interior -- a T-junction. Iterating adds only splits that an
    // actual non-conforming vertex forces, so the result is the minimum RTIN
    // refinement admitting the current selection. Shared midpoint bitmaps
    // across the two root subtrees make a generic bitmap closure over-add,
    // which is why conformance is enforced on the concrete leaf mesh.
    removeJunctions(part) {
        const size = this.size;
        const {refined} = part;
        let changed = false;
        let guard = 0;
        for (;;) {
            const leaves = this.enumerateLeaves(refined);
            // Required vertices: every forced/selected midpoint plus the four
            // corners, whether or not it is a leaf vertex yet. A required
            // point sitting inside some leaf edge is precisely a junction.
            const used = new Set();
            for (let idx = 0; idx < refined.length; idx++) {
                if (refined[idx]) used.add(pointKey(idx % size, (idx / size) | 0));
            }
            const max = size - 1;
            for (const [x, y] of [[0, 0], [max, 0], [0, max], [max, max]]) {
                used.add(pointKey(x, y));
            }
            const edgeBroken = (px, py, qx, qy) => {
                const dx = qx - px;
                const dy = qy - py;
                const steps = Math.max(Math.abs(dx), Math.abs(dy));
                for (let s = 1; s < steps; s++) {
                    const x = px + (dx * s) / steps;
                    const y = py + (dy * s) / steps;
                    if (Number.isInteger(x) && Number.isInteger(y) && used.has(pointKey(x, y))) return true;
                }
                return false;
            };
            let marked = false;
            for (const leaf of leaves) {
                const junction =
                    edgeBroken(leaf.ax, leaf.ay, leaf.bx, leaf.by) ||
                    edgeBroken(leaf.bx, leaf.by, leaf.cx, leaf.cy) ||
                    edgeBroken(leaf.cx, leaf.cy, leaf.ax, leaf.ay);
                if (!junction) continue;
                const mx = (leaf.ax + leaf.bx) >> 1;
                const my = (leaf.ay + leaf.by) >> 1;
                const idx = my * size + mx;
                if (!refined[idx]) {
                    refined[idx] = 1;
                    marked = true;
                    changed = true;
                }
            }
            if (!marked) break;
            if (++guard > size * size) throw new Error('RTIN junction removal did not converge.');
        }
        return changed;
    }

    // Global lattice points currently used as vertices on one tile side.
    // Corners are always vertices even though they are no triangle midpoint.
    sidePoints(part, side) {
        const size = this.size;
        const {refined} = part;
        const max = size - 1;
        const out = new Map(); // global key -> local along-side coordinate
        const add = (x, y) => {
            const X = part.i * max + x;
            const Y = part.j * max + y;
            out.set(pointKey(X, Y), side === 'W' || side === 'E' ? y : x);
        };
        if (side === 'S') {
            add(0, 0); add(max, 0);
            for (let x = 1; x < max; x++) if (refined[x]) add(x, 0);
        } else if (side === 'T') {
            add(0, max); add(max, max);
            for (let x = 1; x < max; x++) if (refined[max * size + x]) add(x, max);
        } else if (side === 'W') {
            add(0, 0); add(0, max);
            for (let y = 1; y < max; y++) if (refined[y * size]) add(0, y);
        } else {
            add(max, 0); add(max, max);
            for (let y = 1; y < max; y++) if (refined[y * size + max]) add(max, y);
        }
        return out;
    }

    // Force a global side point into a tile's selection.
    forceSidePoint(part, side, key) {
        const [X, Y] = key.split(',').map(Number);
        const max = this.size - 1;
        const x = X - part.i * max;
        const y = Y - part.j * max;
        part.refined[y * this.size + x] = 1;
    }

    // Make every shared edge use the same split points on both tiles,
    // preserving each tile's existing selection and adding only minimum
    // RTIN splits. Border edges are left untouched.
    reconcile() {
        let changed = true;
        while (changed) {
            changed = false;
            for (const part of this.parts) {
                for (const side of SIDES) {
                    const [di, dj, nSide] = SIDE_NEIGHBOUR[side];
                    const nIdx = this._indexById.get(`${part.i + di},${part.j + dj}`);
                    if (nIdx === undefined) continue;
                    const neighbour = this.parts[nIdx];
                    const mine = this.sidePoints(part, side);
                    const theirs = this.sidePoints(neighbour, nSide);
                    for (const key of mine.keys()) {
                        if (!theirs.has(key)) {
                            this.forceSidePoint(neighbour, nSide, key);
                            changed = true;
                        }
                    }
                    for (const key of theirs.keys()) {
                        if (!mine.has(key)) {
                            this.forceSidePoint(part, side, key);
                            changed = true;
                        }
                    }
                }
            }
            for (const part of this.parts) this.removeJunctions(part);
        }
        for (const part of this.parts) part.leaves = this.enumerateLeaves(part.refined);
    }

    enumerateLeaves(refined) {
        const size = this.size;
        const max = size - 1;
        const leaves = [];
        const walk = (ax, ay, bx, by, cx, cy) => {
            const mx = (ax + bx) >> 1;
            const my = (ay + by) >> 1;
            if (Math.abs(ax - cx) + Math.abs(ay - cy) > 1 && refined[my * size + mx]) {
                walk(cx, cy, ax, ay, mx, my);
                walk(bx, by, cx, cy, mx, my);
            } else {
                leaves.push({ax, ay, bx, by, cx, cy});
            }
        };
        walk(0, 0, max, max, max, 0);
        walk(max, max, 0, 0, 0, max);
        return leaves;
    }
}

// Barycentric height of a local point on one leaf triangle plane. At a
// triangle vertex this reproduces its terrain height exactly; anywhere else
// it stays on the endpoint's own piecewise-linear surface (raw terrain is
// never substituted for missing vertices).
function planeHeight(part, leaf, lx, ly, size) {
    const {ax, ay, bx, by, cx, cy} = leaf;
    const z = (x, y) => part.terrain[y * size + x];
    const za = z(ax, ay);
    const zb = z(bx, by);
    const zc = z(cx, cy);
    const det = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy);
    const la = ((by - cy) * (lx - cx) + (cx - bx) * (ly - cy)) / det;
    const lb = ((cy - ay) * (lx - cx) + (ax - cx) * (ly - cy)) / det;
    const lc = 1 - la - lb;
    return la * za + lb * zb + lc * zc;
}

function containsPoint(leaf, x, y) {
    const sign = (x1, y1, x2, y2) => (x - x2) * (y1 - y2) - (x1 - x2) * (y - y2);
    const d1 = sign(leaf.ax, leaf.ay, leaf.bx, leaf.by);
    const d2 = sign(leaf.bx, leaf.by, leaf.cx, leaf.cy);
    const d3 = sign(leaf.cx, leaf.cy, leaf.ax, leaf.ay);
    const hasNeg = d1 < 0 || d2 < 0 || d3 < 0;
    const hasPos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(hasNeg && hasPos);
}

// Build the fixed common refinement shared by A and B.
function buildCommon(martini, builderA, builderB) {
    const size = martini.gridSize;
    const max = size - 1;

    const vertexKeys = new Set();
    const collect = builder => {
        for (const part of builder.parts) {
            const gx = part.i * max;
            const gy = part.j * max;
            for (const leaf of part.leaves) {
                vertexKeys.add(pointKey(gx + leaf.ax, gy + leaf.ay));
                vertexKeys.add(pointKey(gx + leaf.bx, gy + leaf.by));
                vertexKeys.add(pointKey(gx + leaf.cx, gy + leaf.cy));
            }
        }
    };
    collect(builderA);
    collect(builderB);

    // Stable global ordering: indices are deterministic for identical input.
    const keys = [...vertexKeys].sort();
    const vertexIndex = new Map(keys.map((key, idx) => [key, idx]));
    const count = keys.length;
    const heightsA = new Float64Array(count);
    const heightsB = new Float64Array(count);

    const evaluate = (builder, out) => {
        const byId = new Map(builder.parts.map(p => [`${p.i},${p.j}`, p]));
        keys.forEach((key, idx) => {
            const [X, Y] = key.split(',').map(Number);
            // A point can sit on an edge/corner shared by up to four tiles;
            // validated sample equality makes every covering tile agree.
            const baseI = Math.floor(X / max);
            const baseJ = Math.floor(Y / max);
            let done = false;
            for (let di = 0; di >= -1 && !done; di--) {
                for (let dj = 0; dj >= -1 && !done; dj--) {
                    const part = byId.get(`${baseI + di},${baseJ + dj}`);
                    if (!part) continue;
                    const lx = X - part.i * max;
                    const ly = Y - part.j * max;
                    if (lx < 0 || ly < 0 || lx > max || ly > max) continue;
                    const leaf = part.leaves.find(t => containsPoint(t, lx, ly));
                    if (!leaf) continue;
                    out[idx] = planeHeight(part, leaf, lx, ly, size);
                    done = true;
                }
            }
            if (!done) throw new Error(`Internal error: no surface covers lattice point (${X}, ${Y}).`);
        });
    };
    evaluate(builderA, heightsA);
    evaluate(builderB, heightsB);

    // Per-tile common vertex set: the union of both conforming endpoint
    // sets. Because each set is junction-free, the same bisection walk over
    // their union is conforming too and welds every shared edge by lattice
    // identity.
    const triangles = [];
    const boundaryChains = new Map(); // "tileId side" -> ordered vertex indices
    const recordChain = (part, side) => {
        const chain = [];
        for (let q = 0; q < size; q++) {
            const x = side === 'E' ? max : side === 'W' ? 0 : q;
            const y = side === 'T' ? max : side === 'S' ? 0 : q;
            const key = pointKey(part.i * max + x, part.j * max + y);
            if (vertexIndex.has(key)) chain.push(vertexIndex.get(key));
        }
        boundaryChains.set(`${part.i},${part.j} ${side}`, chain);
    };

    for (const part of builderA.parts) {
        const gx = part.i * max;
        const gy = part.j * max;
        const keyAt = (x, y) => pointKey(gx + x, gy + y);
        const walk = (ax, ay, bx, by, cx, cy) => {
            const mx = (ax + bx) >> 1;
            const my = (ay + by) >> 1;
            if (Math.abs(ax - cx) + Math.abs(ay - cy) > 1 && vertexIndex.has(keyAt(mx, my))) {
                walk(cx, cy, ax, ay, mx, my);
                walk(bx, by, cx, cy, mx, my);
            } else {
                triangles.push(
                    vertexIndex.get(keyAt(ax, ay)),
                    vertexIndex.get(keyAt(bx, by)),
                    vertexIndex.get(keyAt(cx, cy)));
            }
        };
        walk(0, 0, max, max, max, 0);
        walk(max, max, 0, 0, 0, max);
        for (const side of SIDES) recordChain(part, side);
    }

    const indexGrids = (builder) => {
        const grids = new Map();
        for (const part of builder.parts) {
            const grid = new Int32Array(size * size).fill(-1);
            const gx = part.i * max;
            const gy = part.j * max;
            for (const leaf of part.leaves) {
                for (const [x, y] of [[leaf.ax, leaf.ay], [leaf.bx, leaf.by], [leaf.cx, leaf.cy]]) {
                    grid[y * size + x] = vertexIndex.get(pointKey(gx + x, gy + y));
                }
            }
            grids.set(`${part.i},${part.j}`, grid);
        }
        return grids;
    };

    const endpointTriangles = (builder) => {
        const out = new Map();
        for (const part of builder.parts) {
            const gx = part.i * max;
            const gy = part.j * max;
            out.set(`${part.i},${part.j}`, part.leaves.map(leaf => [
                vertexIndex.get(pointKey(gx + leaf.ax, gy + leaf.ay)),
                vertexIndex.get(pointKey(gx + leaf.bx, gy + leaf.by)),
                vertexIndex.get(pointKey(gx + leaf.cx, gy + leaf.cy)),
            ]));
        }
        return out;
    };

    return {
        keys,
        vertexIndex,
        heightsA,
        heightsB,
        triangles: Uint32Array.from(triangles),
        boundaryChains,
        gridA: indexGrids(builderA),
        gridB: indexGrids(builderB),
        trisA: endpointTriangles(builderA),
        trisB: endpointTriangles(builderB),
        partsA: builderA.parts,
        partsB: builderB.parts,
    };
}

// Immutable result: owns its heights and triangle indices.
export class TerrainTransition {
    constructor(common, gridSize) {
        this._keys = common.keys;
        this._vertexIndex = common.vertexIndex;
        this._heightsA = common.heightsA;
        this._heightsB = common.heightsB;
        this._triangles = common.triangles;
        this._chains = common.boundaryChains;
        this._gridA = common.gridA;
        this._gridB = common.gridB;
        this._trisA = common.trisA;
        this._trisB = common.trisB;
        this._gridSize = gridSize;

        const xy = new Int32Array(common.keys.length * 2);
        common.keys.forEach((key, idx) => {
            const [x, y] = key.split(',').map(Number);
            xy[2 * idx] = x;
            xy[2 * idx + 1] = y;
        });
        this._vertices = xy;
    }

    get gridSize() {
        return this._gridSize;
    }

    get vertexCount() {
        return this._keys.length;
    }

    get triangleCount() {
        return this._triangles.length / 3;
    }

    // Global integer lattice XY of every common vertex.
    get vertices() {
        return this._vertices;
    }

    // Triangle indices of the fixed common refinement.
    get triangles() {
        return this._triangles;
    }

    // Per-vertex heights of the interpolated surface at u.
    getHeights(u = 0) {
        if (typeof u !== 'number' || !Number.isFinite(u) || u < 0 || u > 1) {
            throw new Error(`Expected u in [0, 1], got ${u}.`);
        }
        const out = new Float64Array(this._keys.length);
        for (let i = 0; i < out.length; i++) {
            out[i] = this._heightsA[i] + (this._heightsB[i] - this._heightsA[i]) * u;
        }
        return out;
    }

    // Height of one common lattice vertex at u.
    getHeightAt(X, Y, u = 0) {
        finiteNumber(X, 'X');
        finiteNumber(Y, 'Y');
        const idx = this._vertexIndex.get(pointKey(X, Y));
        if (idx === undefined) throw new Error(`(${X}, ${Y}) is not a vertex of this transition.`);
        if (typeof u !== 'number' || !Number.isFinite(u) || u < 0 || u > 1) {
            throw new Error(`Expected u in [0, 1], got ${u}.`);
        }
        return this._heightsA[idx] + (this._heightsB[idx] - this._heightsA[idx]) * u;
    }

    // Height of the interpolated surface at any global point, located on the
    // common triangulation (works for points that are not mesh vertices).
    sampleHeight(X, Y, u = 0) {
        finiteNumber(X, 'X');
        finiteNumber(Y, 'Y');
        const heights = this.getHeights(u);
        const v = this._vertices;
        const tri = this._triangles;
        for (let t = 0; t < tri.length; t += 3) {
            const ia = tri[t];
            const ib = tri[t + 1];
            const ic = tri[t + 2];
            const ax = v[2 * ia];
            const ay = v[2 * ia + 1];
            const bx = v[2 * ib];
            const by = v[2 * ib + 1];
            const cx = v[2 * ic];
            const cy = v[2 * ic + 1];
            if (X < Math.min(ax, bx, cx) || X > Math.max(ax, bx, cx) ||
                Y < Math.min(ay, by, cy) || Y > Math.max(ay, by, cy)) continue;
            const det = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy);
            const la = ((by - cy) * (X - cx) + (cx - bx) * (Y - cy)) / det;
            const lb = ((cy - ay) * (X - cx) + (ax - cx) * (Y - cy)) / det;
            const lc = 1 - la - lb;
            if (la >= -1e-12 && lb >= -1e-12 && lc >= -1e-12) {
                return la * heights[ia] + lb * heights[ib] + lc * heights[ic];
            }
        }
        throw new Error(`(${X}, ${Y}) is outside the transition's surface.`);
    }

    // Endpoint index grid: Int32Array of gridSize^2 global vertex indices,
    // -1 where the finalized endpoint mesh uses no vertex there. This lets
    // callers draw only the real endpoint level after a transition ends.
    getEndpointIndexGrid(endpoint, i, j) {
        const grids = endpoint === 'A' ? this._gridA : endpoint === 'B' ? this._gridB : null;
        if (!grids) throw new Error(`Endpoint must be 'A' or 'B', got ${endpoint}.`);
        const grid = grids.get(`${i},${j}`);
        if (!grid) throw new Error(`Unknown tile (${i}, ${j}).`);
        // Defensive copy: caller mutation must never corrupt the owned result.
        return grid.slice();
    }

    // Finalized endpoint leaf triangles as triples of common vertex indices.
    getEndpointTriangles(endpoint, i, j) {
        const store = endpoint === 'A' ? this._trisA : endpoint === 'B' ? this._trisB : null;
        if (!store) throw new Error(`Endpoint must be 'A' or 'B', got ${endpoint}.`);
        const tris = store.get(`${i},${j}`);
        if (!tris) throw new Error(`Unknown tile (${i}, ${j}).`);
        return tris.map(t => [...t]);
    }

    // Ordered common vertex indices along one tile side; consecutive entries
    // are the welded edge segments. Neighbouring tiles return the exact same
    // index sequence on their touching sides.
    getSideChain(i, j, side) {
        if (!SIDES.includes(side)) throw new Error(`Side must be one of ${SIDES.join(', ')}.`);
        const chain = this._chains.get(`${i},${j} ${side}`);
        if (!chain) throw new Error(`Unknown tile (${i}, ${j}).`);
        return [...chain];
    }
}

// Group transition entry point, used alongside Martini.createTile/getMesh.
//
// tiles: [{
//   i, j,                       // integer lattice cell coordinates
//   terrain?,                   // optional shared (2^k+1)^2 heights
//   A: {terrain?, maxError},    // endpoint A; terrain falls back to tile.terrain
//   B: {terrain?, maxError},    // endpoint B; endpoints may share one terrain
// }]
//
// Throws on invalid input before building anything; a previously returned
// transition is never touched or overwritten.
export function createTerrainTransition(MartiniClass, tiles) {
    const {tiles: resolved, gridSize} = resolveTiles(tiles);
    validateSharedSamples(resolved, gridSize, 'A');
    validateSharedSamples(resolved, gridSize, 'B');

    const martini = new MartiniClass(gridSize);
    const builderA = new EndpointBuilder(martini, resolved, 'A');
    const builderB = new EndpointBuilder(martini, resolved, 'B');
    builderA.reconcile();
    builderB.reconcile();

    return new TerrainTransition(buildCommon(martini, builderA, builderB), gridSize);
}
