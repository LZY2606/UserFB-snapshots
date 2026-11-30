import assert from 'node:assert/strict';
import Martini from '../index.js';

const martini = new Martini(5);
const terrain = Float32Array.from({length: 25}, (_, index) => {
    const x = index % 5;
    const y = Math.floor(index / 5);
    return 0.5 * x + y + (x === 2 && y === 2 ? 6 : 0);
});
const t = martini.createTile(terrain);
const coarse = t.getMesh(30);
const fine = t.getMesh(0);
const isPeak = (a, i) => a[i] === 2 && a[i + 1] === 2;
const hasPeak = a => a.some((_, i) => i % 2 === 0 && isPeak(a, i));
assert.equal(coarse.triangles.length, 6);
assert(fine.triangles.length > coarse.triangles.length);
assert.equal(hasPeak(coarse.vertices), false);
assert.equal(hasPeak(fine.vertices), true);
for (const index of fine.triangles) assert(index < fine.vertices.length / 2);
console.log('RTIN_SOURCE coarse_faces=2 fine_peak=1 coarse_peak=0');
