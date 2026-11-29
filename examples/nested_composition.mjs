/**
 * VideoForge — nested composition example.
 *
 * Builds an in-memory RGBA scene, nests it two levels deep, then places two
 * instances of the same child composition on a parent timeline at different
 * phases.  A CPU PreviewRenderer writes one non-transparent RGBA frame to the
 * single path supplied on the command line.
 *
 * Run:  node examples/nested_composition.mjs ./out.rgba
 */

import fs from 'node:fs';
import { Project, PreviewRenderer } from '../src/index.js';

const outputPath = process.argv[2];
if (!outputPath) {
  console.error('Usage: node examples/nested_composition.mjs <output.rgba>');
  process.exit(1);
}

const WIDTH = 4;
const HEIGHT = 3;

// ─── 1. Innermost level: a single green video layer ───────────────────────────

const inner = new Project({ name: 'Inner', fps: 24, width: WIDTH, height: HEIGHT });
const innerTrack = inner.addTrack('video', { name: 'Green' });
const innerLeaf = innerTrack.addVideo('memory:green', {
  startTime: 0,
  inPoint: 0,
  outPoint: 10,
});

// ─── 2. Middle level: the inner composition plus a translucent red top layer ──

const middle = new Project({ name: 'Middle', fps: 30, width: WIDTH, height: HEIGHT });
const middleBase = middle.addTrack('video', { name: 'Inner comp' });
middleBase.addComposition(inner.timeline, {
  startTime: 0,
  inPoint: 0,
  outPoint: 10,
  playbackRate: 1,
  opacity: 1,
});
const middleOverlay = middle.addTrack('video', { name: 'Red wash' });
const redLeaf = middleOverlay.addVideo('memory:red', {
  startTime: 0,
  inPoint: 0,
  outPoint: 10,
});

// ─── 3. Root level: two instances of the same middle composition ─────────────

const root = new Project({ name: 'Root', fps: 24, width: WIDTH, height: HEIGHT });
const rootTrack = root.addTrack('video', { name: 'Composition instances' });

// Instance A starts at root time 0 and plays the child at 1×.
rootTrack.addComposition(middle.timeline, {
  startTime: 0,
  inPoint: 0,
  outPoint: 8,
  playbackRate: 1,
  opacity: 1,
});

// Instance B starts at root time 2 and plays the child at 2×; its opacity applies
// once to the whole composited child (not to each leaf).
rootTrack.addComposition(middle.timeline, {
  startTime: 2,
  inPoint: 0,
  outPoint: 8,
  playbackRate: 2,
  opacity: 0.5,
});

// ─── 4. In-memory frame provider ─────────────────────────────────────────────

const FRAMES = new Map([
  [innerLeaf, [0, 220, 60, 255]],   // opaque green
  [redLeaf, [220, 30, 30, 128]],    // half-transparent red
]);

function readFrame(clip, sourceTime) {
  const rgba = FRAMES.get(clip);
  if (!rgba) throw new Error(`No in-memory frame for clip ${clip.id}`);
  const data = new Uint8ClampedArray(WIDTH * HEIGHT * 4);
  for (let i = 0; i < data.length; i += 4) {
    data[i] = rgba[0];
    data[i + 1] = rgba[1];
    data[i + 2] = rgba[2];
    data[i + 3] = rgba[3];
  }
  return { width: WIDTH, height: HEIGHT, data };
}

// ─── 5. Render one frame and write raw RGBA bytes ────────────────────────────

const renderer = new PreviewRenderer(root.timeline, {
  cpu: { width: WIDTH, height: HEIGHT, readFrame },
});

const frame = await renderer.render(3);
fs.writeFileSync(outputPath, frame.data);

console.log(`Rendered ${frame.width}x${frame.height} frame to ${outputPath} (${frame.data.length} bytes)`);
console.log(`First pixel: [${frame.data[0]}, ${frame.data[1]}, ${frame.data[2]}, ${frame.data[3]}]`);
