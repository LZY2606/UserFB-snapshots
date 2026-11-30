// Target tests for the group LOD transition entry.
//
// Two adjacent 5x5 (2^2+1) tiles on one integer lattice. One side goes
// coarse -> fine while the other goes fine -> coarse. Heights are checked at
// coordinates that are not vertices of either endpoint triangle set, seams
// are welded by global lattice identity, and a bump the coarse endpoint does
// not adopt must be evaluated from the coarse triangle plane rather than
// from the raw terrain sample.

import Martini from '../index.js';
import {createTerrainTransition} from '../lod_transition.js';

const N = 5;                 // 2^k + 1 with k = 2
const TILE = N - 1;          // lattice cells per tile edge
const COARSE = 1000;         // above every accumulated error here -> root only
const FINE = 0;
const EPS = 1e-10;

// A single global height field over the 2x1 tile rectangle; slicing it makes
// the shared edge samples identical by construction.
function mainField(X, Y) {
    let z = X + 2 * Y;
    if (X === 1 && Y === 1) z += 12;   // interior bump of tile 0
    if (X === 6 && Y === 2) z += 8;    // interior bump of tile 1 (local 2,2)
    return z;
}

function slice(field, tileI, tileJ = 0) {
    return Float32Array.from({length: N * N}, (_, p) => {
        const x = p % N;
        const y = (p / N) | 0;
        return field(tileI * TILE + x, tileJ * TILE + y);
    });
}

function buildMain() {
    const t0 = slice(mainField, 0);
    const t1 = slice(mainField, 1);
    const martini = new Martini(N);
    const transition = martini.createTerrainTransition([
        {i: 0, j: 0, terrain: t0, A: {maxError: COARSE}, B: {maxError: FINE}},
        {i: 1, j: 0, terrain: t1, A: {maxError: FINE}, B: {maxError: COARSE}},
    ]);
    return {transition, t0, t1};
}

// Independent reference: the piecewise-linear surface MARTINI itself produces
// for one tile, evaluated at a local point on whichever leaf covers it.
function martiniSurface(terrain, maxError, lx, ly) {
    const tile = new Martini(N).createTile(Float32Array.from(terrain));
    const mesh = tile.getMesh(maxError);
    const verts = mesh.vertices;
    const point = (idx) => [verts[2 * idx], verts[2 * idx + 1]];
    const inside = (ax, ay, bx, by, cx, cy) => {
        const s = (x1, y1, x2, y2) => (lx - x2) * (y1 - y2) - (x1 - x2) * (ly - y2);
        const d = [s(ax, ay, bx, by), s(bx, by, cx, cy), s(cx, cy, ax, ay)];
        return !(d.some(v => v < 0) && d.some(v => v > 0));
    };
    for (let t = 0; t < mesh.triangles.length; t += 3) {
        const [a, b, c] = [mesh.triangles[t], mesh.triangles[t + 1], mesh.triangles[t + 2]].map(point);
        if (!inside(a[0], a[1], b[0], b[1], c[0], c[1])) continue;
        const [ax, ay] = a, [bx, by] = b, [cx, cy] = c;
        const det = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy);
        const la = ((by - cy) * (lx - cx) + (cx - bx) * (ly - cy)) / det;
        const lb = ((cy - ay) * (lx - cx) + (ax - cx) * (ly - cy)) / det;
        const lc = 1 - la - lb;
        const h = (x, y) => terrain[y * N + x];
        return la * h(ax, ay) + lb * h(bx, by) + lc * h(cx, cy);
    }
    throw new Error(`reference surface does not cover (${lx}, ${ly})`);
}

// Minimum conforming RTIN refinement of forced hypotenuse midpoints,
// implemented independently of the production code: repeatedly split any
// leaf carrying a required vertex in the interior of one of its edges
// (a T-junction) until the mesh is conforming.
function rtinClosure(forcedIndices) {
    const on = new Uint8Array(N * N);
    for (const idx of forcedIndices) on[idx] = 1;
    const leaves = () => {
        const out = [];
        const walk = (ax, ay, bx, by, cx, cy) => {
            const mx = (ax + bx) >> 1;
            const my = (ay + by) >> 1;
            if (Math.abs(ax - cx) + Math.abs(ay - cy) > 1 && on[my * N + mx]) {
                walk(cx, cy, ax, ay, mx, my);
                walk(bx, by, cx, cy, mx, my);
            } else {
                out.push({ax, ay, bx, by, cx, cy});
            }
        };
        walk(0, 0, TILE, TILE, TILE, 0);
        walk(TILE, TILE, 0, 0, 0, TILE);
        return out;
    };
    const key = (x, y) => `${x},${y}`;
    for (let guard = 0; guard < N * N; guard++) {
        const current = leaves();
        const required = new Set([key(0, 0), key(TILE, 0), key(0, TILE), key(TILE, TILE)]);
        for (let i = 0; i < on.length; i++) if (on[i]) required.add(key(i % N, (i / N) | 0));
        const broken = (px, py, qx, qy) => {
            const dx = qx - px, dy = qy - py;
            const steps = Math.max(Math.abs(dx), Math.abs(dy));
            for (let s = 1; s < steps; s++) {
                const x = px + (dx * s) / steps;
                const y = py + (dy * s) / steps;
                if (Number.isInteger(x) && Number.isInteger(y) && required.has(key(x, y))) return true;
            }
            return false;
        };
        let marked = false;
        for (const leaf of current) {
            if (broken(leaf.ax, leaf.ay, leaf.bx, leaf.by) ||
                broken(leaf.bx, leaf.by, leaf.cx, leaf.cy) ||
                broken(leaf.cx, leaf.cy, leaf.ax, leaf.ay)) {
                const mx = (leaf.ax + leaf.bx) >> 1;
                const my = (leaf.ay + leaf.by) >> 1;
                if (!on[my * N + mx]) {
                    on[my * N + mx] = 1;
                    marked = true;
                }
            }
        }
        if (!marked) break;
    }
    const needed = new Set();
    for (let i = 0; i < on.length; i++) if (on[i]) needed.add(i);
    return needed;
}

export const cases = {
    // Endpoint selection, minimum seam splits, validation and ownership.
    async endpoints(check) {
        const {transition, t0, t1} = buildMain();

        // Coarse -> fine on tile 0, fine -> coarse on tile 1.
        const a0 = transition.getEndpointTriangles('A', 0, 0).length;
        const b0 = transition.getEndpointTriangles('B', 0, 0).length;
        const a1 = transition.getEndpointTriangles('A', 1, 0).length;
        const b1 = transition.getEndpointTriangles('B', 1, 0).length;
        check(a0 < b0, `tile 0 must go coarse->fine, got ${a0} -> ${b0}`);
        check(a1 > b1, `tile 1 must go fine->coarse, got ${a1} -> ${b1}`);
        check(b1 === 2, `coarse endpoint keeps its two root triangles, got ${b1}`);

        // The finalized endpoint reproduces MARTINI's own RTIN choice where no
        // seam forcing is involved: tile 1 B is coarse and its west side is the
        // only shared edge, but its outer (east) border must stay root-level.
        const gridB1 = transition.getEndpointIndexGrid('B', 1, 0);
        check(gridB1[TILE * N + TILE] !== -1 && gridB1[0 * N + TILE] !== -1, 'east corners present');
        check(gridB1[1 * N + TILE] === -1, 'no neighbour on the east border: no split at y=1');
        check(gridB1[2 * N + TILE] === -1, 'no neighbour on the east border: no split at y=2');
        check(gridB1[3 * N + TILE] === -1, 'no neighbour on the east border: no split at y=3');

        // Endpoint index grids mark exactly the vertices each finalized mesh
        // uses; the interior bump of tile 0 is absent from the coarse endpoint.
        const gridA0 = transition.getEndpointIndexGrid('A', 0, 0);
        const gridB0 = transition.getEndpointIndexGrid('B', 0, 0);
        check(gridA0[1 * N + 1] === -1, 'coarse endpoint A does not adopt the (1,1) bump');
        check(gridB0[1 * N + 1] !== -1, 'fine endpoint B adopts the (1,1) bump');
        const gridA1 = transition.getEndpointIndexGrid('A', 1, 0);
        check(gridA1[2 * N + 2] !== -1, 'fine endpoint A adopts tile 1 local (2,2) bump');
        check(gridB1[2 * N + 2] === -1, 'coarse endpoint B ignores tile 1 local (2,2) bump');

        // Minimum added RTIN splits: put a bump on the shared edge so the
        // coarse neighbour is forced to split; its non-corner vertices must be
        // exactly the geometric RTIN closure of the forced edge midpoints.
        const seamField = (X, Y) => X + 2 * Y + (X === TILE && Y === 2 ? 10 : 0);
        const s0 = slice(seamField, 0);
        const s1 = slice(seamField, 1);
        const forced = createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: s0, A: {maxError: COARSE}, B: {maxError: COARSE}},
            {i: 1, j: 0, terrain: s1, A: {maxError: FINE}, B: {maxError: COARSE}},
        ]);
        // What the fine tile selected along its west side (from MARTINI itself).
        const fineMesh = new Martini(N).createTile(s1).getMesh(FINE);
        const forcedWest = new Set();
        for (let p = 0; p < fineMesh.vertices.length; p += 2) {
            if (fineMesh.vertices[p] === 0) forcedWest.add(fineMesh.vertices[p + 1]);
        }
        const forcedMidpoints = [...forcedWest].filter(y => y > 0 && y < TILE).map(y => y * N + TILE);
        const expected = rtinClosure(forcedMidpoints);
        const forcedGrid = forced.getEndpointIndexGrid('A', 0, 0);
        const actual = new Set();
        for (let idx = 0; idx < forcedGrid.length; idx++) {
            const x = idx % N, y = (idx / N) | 0;
            const isCorner = (x === 0 || x === TILE) && (y === 0 || y === TILE);
            if (forcedGrid[idx] !== -1 && !isCorner) actual.add(idx);
        }
        check(actual.size === expected.size, 'minimum split: same number of added midpoints');
        for (const idx of expected) check(actual.has(idx), `minimum split closure contains grid index ${idx}`);
        for (const idx of actual) check(expected.has(idx), `no split beyond the RTIN closure at index ${idx}`);
        // The opposite, neighbour-free border remains untouched (no skirts).
        const westBorder = [0, 1, 2, 3, 4].map(y => forcedGrid[y * N]);
        check(westBorder[1] === -1 && westBorder[2] === -1 && westBorder[3] === -1,
            'border without a neighbour is never refined');

        // Validation failures throw before a result is built and never overwrite
        // a previously produced, still usable transition.
        const before = transition.vertexCount;
        const boom = (fn) => {
            let threw = false;
            try { fn(); } catch { threw = true; }
            check(threw, 'invalid input must throw');
        };
        boom(() => createTerrainTransition(Martini, []));
        boom(() => createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: new Float32Array(16), A: {maxError: 0}, B: {maxError: 0}},
        ]));
        boom(() => createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: t0, A: {maxError: -1}, B: {maxError: 0}},
        ]));
        const nan = Float32Array.from(t0); nan[2] = NaN;
        boom(() => createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: nan, A: {maxError: 0}, B: {maxError: 0}},
        ]));
        const mismatched = Float32Array.from(t1); mismatched[0] += 1;
        boom(() => createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: t0, A: {maxError: 0}, B: {maxError: 0}},
            {i: 1, j: 0, terrain: mismatched, A: {maxError: 0}, B: {maxError: 0}},
        ]));
        boom(() => createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: t0, A: {maxError: 0}, B: {maxError: 0}},
            {i: 0, j: 0, terrain: t0, A: {maxError: 0}, B: {maxError: 0}},
        ]));
        check(transition.vertexCount === before, 'a failed build keeps the previous transition intact');

        // Endpoints may carry distinct terrains or share one terrain.
        const base = Float32Array.from({length: N * N}, (_, p) => (p % N) + 2 * ((p / N) | 0));
        const hA = Float32Array.from(base); hA[1 * N + 1] += 10;
        const hB = Float32Array.from(base); hB[3 * N + 3] += 10;
        const explicit = createTerrainTransition(Martini, [
            {i: 0, j: 0, A: {terrain: hA, maxError: FINE}, B: {terrain: hB, maxError: FINE}},
        ]);
        check(Math.abs(explicit.getHeightAt(1, 1, 0) - 13) < EPS, 'endpoint A uses its own terrain');
        check(Math.abs(explicit.getHeightAt(1, 1, 1) - 3) < EPS, 'endpoint B uses its own terrain');
        const shared = createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: base, A: {maxError: COARSE}, B: {maxError: FINE}},
        ]);
        check(shared.vertexCount > 0 && shared.triangleCount > 0, 'one shared terrain drives both endpoints');

        // Ownership: mutating the inputs after the build changes nothing.
        const snapshotHeights = Array.from(transition.getHeights(0.375));
        const snapshotTris = transition.triangles.length;
        t0.fill(999); t1.fill(-999);
        check(transition.triangles.length === snapshotTris, 'triangle indices survive input mutation');
        check(transition.getHeights(0.375).every((h, i) => h === snapshotHeights[i]),
            'owned heights survive input mutation');
    },

    // Seam welding by integer lattice identity and per-segment height sharing.
    async seams(check) {
        const {transition} = buildMain();
        const east = transition.getSideChain(0, 0, 'E');
        const west = transition.getSideChain(1, 0, 'W');
        check(east.length === west.length, 'shared edge has the same number of segments on both tiles');
        check(east.every((idx, q) => idx === west[q]), 'seam vertices share global integer indices, not floats');

        const verts = transition.vertices;
        for (const idx of east) {
            check(verts[2 * idx] === TILE, `seam vertex ${idx} sits on the global seam line`);
        }

        // Every edge segment: both sides reference the identical index pair,
        // and the interpolated height is continuous through it at every u.
        for (let q = 0; q < east.length - 1; q++) {
            const i1 = east[q], i2 = east[q + 1];
            check(west[q] === i1 && west[q + 1] === i2, `segment ${q} is welded by identity`);
            const Y1 = verts[2 * i1 + 1], Y2 = verts[2 * i2 + 1];
            const Ym = (Y1 + Y2) / 2;
            for (const u of [0, 0.25, 0.5, 0.75, 1]) {
                const heights = transition.getHeights(u);
                const onSeam = transition.sampleHeight(TILE, Ym, u);
                const expected = (heights[i1] + heights[i2]) / 2;
                check(Math.abs(onSeam - expected) < EPS,
                    `seam segment ${q} height matches its shared edge at u=${u}`);
            }
        }

        // Deterministic seam indices: a fresh build over copies yields the
        // exact same welding, regardless of call order.
        const again = buildMain().transition;
        check(again.getSideChain(0, 0, 'E').every((idx, q) => idx === east[q]),
            'seam indices are deterministic across builds');
        const reordered = [
            again.getHeightAt(TILE, 2, 0.2),
            again.sampleHeight(2.5, 1.5, 0.7),
            JSON.stringify(again.getSideChain(1, 0, 'W')),
        ];
        const normal = [
            buildMain().transition.getHeightAt(TILE, 2, 0.2),
            buildMain().transition.sampleHeight(2.5, 1.5, 0.7),
            JSON.stringify(buildMain().transition.getSideChain(1, 0, 'W')),
        ];
        check(reordered[0] === normal[0] && reordered[1] === normal[1] && reordered[2] === normal[2],
            'query order does not change results');

        // Four tiles meeting at one global corner resolve to one vertex index.
        const cornerField = (X, Y) => X + 2 * Y + (X === TILE && Y === TILE ? 7 : 0);
        const tiles = [];
        for (const i of [0, 1]) for (const j of [0, 1]) {
            tiles.push({
                i, j,
                terrain: slice(cornerField, i, j),
                A: {maxError: FINE}, B: {maxError: COARSE},
            });
        }
        const four = createTerrainTransition(Martini, tiles);
        const cornerIds = [
            four.getEndpointIndexGrid('A', 0, 0)[TILE * N + TILE], // local (4,4)
            four.getEndpointIndexGrid('A', 1, 0)[TILE * N + 0],    // local (0,4)
            four.getEndpointIndexGrid('A', 0, 1)[0 * N + TILE],    // local (4,0)
            four.getEndpointIndexGrid('A', 1, 1)[0],                // local (0,0)
        ];
        check(cornerIds.every(id => id === cornerIds[0] && id !== -1),
            'the shared corner is one lattice identity across four tiles');
        check(four.getSideChain(0, 0, 'E').every((id, q) => id === four.getSideChain(1, 0, 'W')[q]),
            'vertical seam of the 2x2 group welds');
        check(four.getSideChain(0, 0, 'T').every((id, q) => id === four.getSideChain(0, 1, 'S')[q]),
            'horizontal seam of the 2x2 group welds');
    },

    // Per-vertex interpolation and exact endpoint-surface reproduction.
    async interpolation(check) {
        const {transition} = buildMain();

        // Known lattice-point heights, including points the coarse endpoint
        // does not carry as vertices (evaluated on its covering leaf plane).
        const bump0Raw = mainField(1, 1);           // 15
        check(bump0Raw === 15, 'fixture sanity: raw bump sample is 15');
        check(Math.abs(transition.getHeightAt(1, 1, 0) - 3) < EPS,
            'u=0 keeps the coarse plane height (3), not the raw sample (15)');
        check(Math.abs(transition.getHeightAt(1, 1, 1) - 15) < EPS, 'u=1 reaches the fine raw height');
        check(Math.abs(transition.getHeightAt(1, 1, 0.5) - 9) < EPS, 'u=1/2 is the per-vertex midpoint');

        check(Math.abs(transition.getHeightAt(6, 2, 0) - 18) < EPS, 'fine A keeps tile-1 bump raw height 18');
        check(Math.abs(transition.getHeightAt(6, 2, 1) - 10) < EPS, 'coarse B plane height is 10');
        check(Math.abs(transition.getHeightAt(6, 2, 0.5) - 14) < EPS, 'tile-1 bump midpoint is 14');

        // Non-vertex probes compared against MARTINI's own endpoint surfaces.
        const probes = [
            [0.8, 2.5, 0], [1.3, 0.7, 0], [2.2, 3.1, 1],
            [5.6, 1.4, 0], [6.5, 2.5, 1], [7.1, 0.6, 0],
        ];
        for (const [X, Y, u] of probes) {
            const tileI = X >= TILE ? 1 : 0;
            const lx = X - tileI * TILE;
            const maxError = (tileI === 0 ? (u === 0 ? COARSE : FINE) : (u === 0 ? FINE : COARSE));
            // Independent reference straight from MARTINI's own endpoint mesh.
            const reference = martiniSurface(
                slice(mainField, tileI), maxError, lx, Y);
            const got = transition.sampleHeight(X, Y, u);
            check(Math.abs(got - reference) < 1e-9,
                `u=${u} surface at (${X},${Y}) equals the endpoint mesh: ${got} vs ${reference}`);
        }

        // Explicit known midpoint values on points that are not triangle
        // vertices of either endpoint.
        check(Math.abs(transition.sampleHeight(1.3, 0.7, 0.5) - 6.9) < EPS, 'known midpoint (1.3,0.7)');
        check(Math.abs(transition.sampleHeight(5.6, 1.4, 0.5) - 10) < EPS, 'known midpoint (5.6,1.4)');
        check(Math.abs(transition.sampleHeight(6.5, 2.5, 0.5) - 13.5) < EPS, 'known midpoint (6.5,2.5)');

        // The whole u=0 and u=1 piecewise-linear surfaces equal the endpoint
        // meshes despite their different triangle counts, on a dense probe set.
        let compared = 0;
        for (let tileI = 0; tileI < 2; tileI++) {
            const terrain = slice(mainField, tileI);
            for (let lx = 0.3; lx < TILE; lx += 0.7) {
                for (let ly = 0.4; ly < TILE; ly += 0.7) {
                    const X = tileI * TILE + lx;
                    const refA = martiniSurface(terrain, tileI === 0 ? COARSE : FINE, lx, ly);
                    const refB = martiniSurface(terrain, tileI === 0 ? FINE : COARSE, lx, ly);
                    check(Math.abs(transition.sampleHeight(X, ly, 0) - refA) < 1e-9,
                        'dense u=0 surface equality with endpoint A');
                    check(Math.abs(transition.sampleHeight(X, ly, 1) - refB) < 1e-9,
                        'dense u=1 surface equality with endpoint B');
                    const mid = transition.sampleHeight(X, ly, 0.5);
                    check(Math.abs(mid - (refA + refB) / 2) < 1e-9, 'dense u=1/2 pointwise midpoint');
                    compared++;
                }
            }
        }
        check(compared >= 10, `dense comparison actually covered points (${compared})`);

        // Dedicated bump case: center bump the coarse endpoint never adopts.
        const bumpy = Float32Array.from(
            {length: N * N}, (_, p) => (p % N) + 2 * ((p / N) | 0));
        bumpy[2 * N + 2] += 12;
        const bumpTransition = createTerrainTransition(Martini, [
            {i: 0, j: 0, terrain: bumpy, A: {maxError: COARSE}, B: {maxError: FINE}},
        ]);
        check(bumpTransition.getEndpointIndexGrid('A', 0, 0)[2 * N + 2] === -1,
            'coarse endpoint has no vertex at the bump');
        check(Math.abs(bumpTransition.getHeightAt(2, 2, 0) - 6) < EPS,
            'coarse surface height is the root-triangle plane value 6');
        check(bumpTransition.getHeightAt(2, 2, 0) !== bumpy[2 * N + 2],
            'raw terrain substitution would wrongly change the coarse surface');
        check(Math.abs(bumpTransition.getHeightAt(2, 2, 1) - 18) < EPS, 'fine endpoint keeps the bump 18');
        check(Math.abs(bumpTransition.sampleHeight(2, 2, 0.5) - 12) < EPS, 'bump midpoint is 12');

        // u domain validation.
        let rejected = false;
        try { transition.getHeights(1.1); } catch { rejected = true; }
        check(rejected, 'u outside [0,1] is rejected');
        rejected = false;
        try { transition.getHeights(-0.01); } catch { rejected = true; }
        check(rejected, 'negative u is rejected');
    },
};
