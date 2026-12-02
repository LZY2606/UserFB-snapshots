// Example: per-face shadow atlas allocation with ShadowFaceAtlas.
//
// Runs a small four-frame scenario against the production allocator:
//   frame 1 - one omni light with six 16px faces is placed
//   frame 2 - a second omni light is placed into the remaining blocks
//   frame 3 - a 32px omni cannot fit its six faces and is rejected (rollback)
//   frame 4 - the second omni disappears; its blocks are recycled and merged, and a
//             new 32px spot reuses the merged buddy block
//
// Usage: node examples/shadow-face-atlas.mjs <output-directory>
// Writes <output-directory>/atlas.json as { frames: [{ allocations, rejected, moved }] },
// where every frame is the owned snapshot returned by the production ShadowFaceAtlas.

import fs from 'node:fs';
import path from 'node:path';
import { ShadowFaceAtlas } from '../src/scene/lighting/shadow-face-atlas.js';

const outputDir = process.argv[2];
if (!outputDir) {
    console.error('usage: node examples/shadow-face-atlas.mjs <output-directory>');
    process.exit(1);
}

// 64x64 atlas, smallest face/block 16px (the engine uses the same 16px minimum).
const atlas = new ShadowFaceAtlas(64, 16);

const frames = [];
const record = (label, requests) => {
    const result = atlas.update(requests);
    frames.push({ ...result });
    const summary = result.allocations
        .map(a => `${a.id}:[${a.faces.map(f => `(${f[0]},${f[1]},${f[2]})`).join(' ')}]`)
        .join(' ');
    console.log(`${label}: allocations=[${summary}] rejected=[${result.rejected}] moved=[${result.moved}]`);
    return result;
};

// Frame 1: a single 16px omni (six faces).
record('frame 1', [
    { id: 1, type: 'omni', faceSize: 16, priority: 10 }
]);

// Frame 2: add a second 16px omni; both succeed.
record('frame 2', [
    { id: 1, type: 'omni', faceSize: 16, priority: 10 },
    { id: 2, type: 'omni', faceSize: 16, priority: 5 }
]);

// Frame 3: a 32px omni needs six 32px blocks but only one free 32px block exists;
// the whole light is rolled back and reported as rejected.
record('frame 3', [
    { id: 1, type: 'omni', faceSize: 16, priority: 10 },
    { id: 2, type: 'omni', faceSize: 16, priority: 5 },
    { id: 3, type: 'omni', faceSize: 32, priority: 1 }
]);

// Frame 4: light 2 disappears (its blocks are recycled and free siblings merged) and a
// new 32px spot arrives; the spot takes the merged 32px block at (0, 32).
record('frame 4', [
    { id: 1, type: 'omni', faceSize: 16, priority: 10 },
    { id: 4, type: 'spot', faceSize: 32, priority: 1 }
]);

fs.mkdirSync(outputDir, { recursive: true });
const artifact = path.join(outputDir, 'atlas.json');
fs.writeFileSync(artifact, `${JSON.stringify({ frames }, null, 2)}\n`);
console.log(`wrote ${artifact} (${frames.length} frames)`);
