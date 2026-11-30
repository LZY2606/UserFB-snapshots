import assert from 'node:assert/strict';
import {icosphere} from '../index.js';

const mesh = icosphere({radius: 2, subdivisions: 1});
assert.equal(mesh.positions.length / 3, 59);
assert.equal(mesh.cells.length / 3, 80);
assert.equal(mesh.positions.length, mesh.normals.length);
assert.equal(mesh.uvs.length / 2, 59);
for (let i = 0; i < mesh.positions.length; i += 3) {
    const p = mesh.positions.subarray(i, i + 3);
    assert(Math.abs(Math.hypot(...p) - 2) < 1e-6);
}
for (const index of mesh.cells) assert(index < 59);
console.log('BASELINE primitive-geometry ico_vertices=59 triangles=80 radius=2');
