/**
 * Linked cels feature tests.
 *
 * Runs under `node task_support/run.cjs target`. The `load` helper comes from
 * task_support/platform.cjs and loads the real production classes into a VM.
 * `check(group, condition, message)` is provided by the driver and counts one
 * assertion per call in one of the groups: edit / structure / roundtrip / history.
 */
'use strict';

const fs = require('node:fs');
const path = require('node:path');

const RED = 0xff0000ff;
const BLUE = 0xffff0000;
const GREEN = 0xff00ff00;
const CYAN = 0xff00ffff;
const YELLOW = 0xffffff00;
const MAGENTA = 0xffff00ff;
const WHITE = 0xffffffff;
const ORANGE = 0xff0088ff;

const tick = () => new Promise((resolve) => setImmediate(resolve));
async function settle() {
  await tick();
  await tick();
}

function sameArray(a, b) {
  return Array.isArray(a) && Array.isArray(b) && a.length === b.length &&
    a.every((v, i) => v === b[i]);
}

async function deserializeJson(p, data) {
  return new Promise((resolve, reject) => {
    p.utils.serialization.Deserializer.deserialize(data, resolve, reject);
  });
}

async function deserializeArrayBuffer(p, buffer) {
  return new Promise((resolve) => {
    p.utils.serialization.arraybuffer.ArrayBufferDeserializer.deserialize(buffer, resolve);
  });
}

/**
 * Build a fresh production harness: real model/controller/history/pen classes in
 * a fresh VM context. Each call gets its own document and Frame id counter.
 */
function buildHarness(load, options) {
  options = options || {};
  const layerCount = options.layers || 2;
  const frameCount = options.frames || 2;
  const w = options.width || 4;
  const h = options.height || 4;

  const c = load();
  const p = c.pskl;
  const M = p.model;

  const layers = [];
  for (let li = 0; li < layerCount; li++) {
    const frames = [];
    for (let fi = 0; fi < frameCount; fi++) {
      frames.push(new M.Frame(w, h));
    }
    layers.push(M.Layer.fromFrames('Layer ' + (li + 1), frames));
  }

  const doc = M.Piskel.fromLayers(layers, 12, new M.piskel.Descriptor('Linked cels test', ''));
  const raw = new p.controller.piskel.PiskelController(doc);
  const pub = new p.controller.piskel.PublicPiskelController(raw);
  p.app.piskelController = pub;
  pub.init();

  let history = null;
  if (options.history !== false) {
    history = new p.service.HistoryService(pub);
    history.init();
  }

  const pen = new p.tools.drawing.SimplePen();
  const overlay = new M.Frame(w, h);

  return {c, p, M, doc, raw, pub, history, pen, overlay, layers, w, h};
}

/** Drive the real SimplePen apply/release path (records a stroke history state
 *  when a HistoryService is attached). */
function strokeAt(H, col, row, color) {
  H.c.pskl.app.selectedColorsService.getPrimaryColor = () => color;
  const frame = H.raw.getCurrentFrame();
  H.pen.applyToolAt(col, row, frame, H.overlay, {});
  H.pen.releaseToolAt(col, row, frame, H.overlay, {});
}

function pixel(layer, frameIndex, x, y) {
  return layer.getFrameAt(frameIndex).getPixel(x, y);
}

function allPixels(doc) {
  return doc.getLayers().map((layer) => layer.getFrames().map((frame) => Array.from(frame.getPixels())));
}

async function undoOnce(H) {
  H.history.lastLoadState = -1;
  H.history.undo();
  await settle();
}

async function redoOnce(H) {
  H.history.lastLoadState = -1;
  H.history.redo();
  await settle();
}

async function run({load, check}) {
  const ok = (group, condition, message) => check(group, Boolean(condition), message);
  const eqIndices = (group, actual, expected, message) =>
    ok(group, sameArray(actual, expected), message + ' [got ' + JSON.stringify(actual) +
      ', want ' + JSON.stringify(expected) + ']');
  const eqNum = (group, actual, expected, message) =>
    ok(group, actual === expected, message + ' [got ' + actual + ', want ' + expected + ']');

  await runEditGroup({load, ok, eqIndices, eqNum});
  await runStructureGroup({load, ok, eqIndices, eqNum});
  await runRoundtripGroup({load, ok, eqIndices, eqNum});
  await runHistoryGroup({load, ok, eqIndices, eqNum, undoOnce, redoOnce});

  console.log('linked-cels tests: all groups completed');
}

/* ------------------------------------------------------------------ */
/* edit: drawing propagation + CachedFrameProcessor invalidation       */
/* ------------------------------------------------------------------ */

async function runEditGroup({load, ok, eqIndices, eqNum}) {
  const H = buildHarness(load);
  const {p, M, pub, raw, layers} = H;

  eqIndices('edit', pub.getLinkedFrameIndices(0, 0), [0], 'independent slot reports only itself');
  eqIndices('edit', pub.getLinkedFrameIndices(1, 1), [1], 'independent slot (layer 2) reports only itself');

  pub.duplicateLinkedFrameAt(0);
  eqNum('edit', raw.getFrameCount(), 3, 'linked duplicate inserts one slot in every layer');
  eqNum('edit', raw.getCurrentFrameIndex(), 1, 'the new linked slot is selected');
  eqIndices('edit', pub.getLinkedFrameIndices(0, 0), [0, 1], 'layer 1 group contains slots 0 and 1');
  eqIndices('edit', pub.getLinkedFrameIndices(0, 1), [0, 1], 'group lookup from the new slot is symmetric');
  eqIndices('edit', pub.getLinkedFrameIndices(1, 0), [0, 1], 'layer 2 has its own group');
  ok('edit', layers[0].getFrameAt(0) === layers[0].getFrameAt(1), 'linked slots share one mutable Frame');
  ok('edit', layers[1].getFrameAt(0) === layers[1].getFrameAt(1), 'layer 2 slots share their own Frame');
  ok('edit', layers[0].getFrameAt(0) !== layers[1].getFrameAt(0), 'groups never cross layers');

  // CachedFrameProcessor keyed by Frame hash must recompute after mutations.
  // The processor summarizes the three coordinates exercised below so every
  // mutation path produces an observable new processed value.
  const cache = new M.frame.CachedFrameProcessor();
  let processCount = 0;
  cache.setFrameProcessor((frame) => {
    processCount++;
    return [frame.getPixel(1, 1), frame.getPixel(2, 2), frame.getPixel(3, 3)];
  });
  const cacheSummary = (frame) => cache.get(frame).join(',');
  const EMPTY_SUMMARY = [0, 0, 0].join(',');

  ok('edit', cacheSummary(layers[0].getFrameAt(0)) === EMPTY_SUMMARY, 'cache initially returns transparent summary');
  eqNum('edit', processCount, 1, 'first cache read processes the frame once');

  // Real pen drawing on the selected new slot (layer 1, slot 1).
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  strokeAt(H, 1, 1, RED);

  eqNum('edit', pixel(layers[0], 0, 1, 1), RED, 'red stroke on A\' is visible on original A');
  eqNum('edit', pixel(layers[0], 1, 1, 1), RED, 'red stroke is visible on the drawn member');
  eqNum('edit', pixel(layers[1], 0, 1, 1), 0, 'layer 2 cel is untouched by layer 1 drawing');
  eqNum('edit', pixel(layers[1], 1, 1, 1), 0, 'layer 2 linked member is untouched too');

  ok('edit', cacheSummary(layers[0].getFrameAt(1)) === [RED, 0, 0].join(','),
    'cache read of member B returns the new red summary');
  eqNum('edit', processCount, 2, 'version bump forced a reprocess for the mutated shared frame');
  ok('edit', cacheSummary(layers[0].getFrameAt(0)) === [RED, 0, 0].join(','),
    'cache read of member A returns consistent red summary');
  eqNum('edit', processCount, 2, 'second member hits the fresh cache entry (same Frame hash)');

  // setPixel on one member propagates and invalidates the cache again.
  layers[0].getFrameAt(0).setPixel(2, 2, GREEN);
  eqNum('edit', pixel(layers[0], 1, 2, 2), GREEN, 'setPixel on member A propagates to member A\'');
  ok('edit', cacheSummary(layers[0].getFrameAt(1)) === [RED, GREEN, 0].join(','),
    'cache returns the new setPixel summary on the other member');
  eqNum('edit', processCount, 3, 'setPixel version bump invalidates cached result');

  // clear() on one member clears every member through the shared Frame.
  layers[0].getFrameAt(1).clear();
  eqNum('edit', pixel(layers[0], 0, 1, 1), 0, 'clear on member A\' clears member A pixels');
  eqNum('edit', pixel(layers[0], 0, 2, 2), 0, 'clear removes the setPixel marker on the shared cel');
  ok('edit', cacheSummary(layers[0].getFrameAt(0)) === EMPTY_SUMMARY, 'cache returns cleared summary on next read');
  eqNum('edit', processCount, 4, 'clear version bump invalidates cache');

  // setPixels() replaces the buffer and members still read it.
  const grid = new Uint32Array(H.w * H.h);
  grid[3 * H.w + 3] = BLUE;
  layers[0].getFrameAt(0).setPixels(grid);
  eqNum('edit', pixel(layers[0], 1, 3, 3), BLUE, 'setPixels on member A is read by member A\'');
  ok('edit', cacheSummary(layers[0].getFrameAt(1)) === [0, 0, BLUE].join(','),
    'cache returns the setPixels summary when reading each member');
  eqNum('edit', processCount, 5, 'setPixels version bump invalidates cache');
  ok('edit', cacheSummary(layers[0].getFrameAt(0)) === [0, 0, BLUE].join(','),
    'the first member also reads the fresh cached summary');

  // SimplePen.replay (the history replay entry point) on a layer 2 member
  // updates its linked partner immediately.
  H.pen.replay(layers[1].getFrameAt(0), {pixels: [{col: 0, row: 0, color: CYAN}]});
  eqNum('edit', pixel(layers[1], 1, 0, 0), CYAN, 'pen.replay on layer 2 member syncs its linked slot');

  const cache2 = new M.frame.CachedFrameProcessor();
  let count2 = 0;
  cache2.setFrameProcessor((frame) => {
    count2++;
    return frame.getPixel(0, 0);
  });
  eqNum('edit', cache2.get(layers[1].getFrameAt(0)), CYAN, 'second cache sees replayed cyan on member 1');
  eqNum('edit', cache2.get(layers[1].getFrameAt(1)), CYAN, 'second cache sees replayed cyan on member 2');
  ok('edit', count2 >= 1, 'cache processed the linked frame at least once');

  // Ordinary duplicate still yields an independent pixel copy.
  pub.duplicateFrameAt(0);
  const ordinaryCopy = layers[0].getFrameAt(0); // inserted clone sits at index 0
  ok('edit', ordinaryCopy !== layers[0].getFrameAt(1), 'ordinary duplicate creates a distinct Frame');
  ordinaryCopy.setPixel(0, 0, MAGENTA);
  eqNum('edit', ordinaryCopy.getPixel(0, 0), MAGENTA, 'ordinary copy receives its own mutation');
  eqNum('edit', pixel(layers[0], 1, 0, 0), 0, 'ordinary copy mutation does not touch the source/shared cel');
  eqNum('edit', pixel(layers[0], 1, 3, 3), BLUE, 'source/shared cel keeps its earlier setPixels marker');
}

/* ------------------------------------------------------------------ */
/* structure: move/delete members, layer duplication, layer isolation  */
/* ------------------------------------------------------------------ */

async function runStructureGroup({load, ok, eqIndices, eqNum}) {
  // Exact two-layer A/B scenario from the task description.
  const H = buildHarness(load);
  const {pub, raw, layers, pen} = H;

  // Give the four initial slots recognizable pixels.
  layers[0].getFrameAt(0).setPixel(0, 0, RED);    // layer 1 A
  layers[0].getFrameAt(1).setPixel(0, 0, YELLOW); // layer 1 B
  layers[1].getFrameAt(0).setPixel(0, 0, CYAN);   // layer 2 A
  layers[1].getFrameAt(1).setPixel(0, 0, MAGENTA);// layer 2 B

  pub.duplicateLinkedFrameAt(0); // -> A, A', B in each layer
  eqIndices('structure', pub.getLinkedFrameIndices(0, 0), [0, 1], 'scenario: layer 1 A/A\' linked');
  eqIndices('structure', pub.getLinkedFrameIndices(1, 0), [0, 1], 'scenario: layer 2 A/A\' linked independently');

  // Draw red on layer 1 A' (selected new slot).
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  pen.replay(raw.getCurrentFrame(), {pixels: [{col: 1, row: 1, color: RED}]});
  eqNum('structure', pixel(layers[0], 0, 1, 1), RED, 'red on A\' syncs layer 1 A');
  eqNum('structure', pixel(layers[0], 1, 1, 1), RED, 'red is on A\' itself');
  eqNum('structure', pixel(layers[1], 0, 1, 1), 0, 'layer 2 does not receive layer 1 red');

  // Unlink only layer 1 A'.
  eqNum('structure', pub.unlinkCurrentCel(), true, 'unlinking a grouped slot reports a change');
  eqIndices('structure', pub.getLinkedFrameIndices(0, 0), [0], 'layer 1 A is now alone in its group');
  eqIndices('structure', pub.getLinkedFrameIndices(0, 1), [1], 'layer 1 A\' is an independent slot');
  eqIndices('structure', pub.getLinkedFrameIndices(1, 0), [0, 1], 'layer 2 A/A\' stay linked');
  ok('structure', layers[0].getFrameAt(1) !== layers[0].getFrameAt(0), 'unlinked slot owns a new Frame');
  ok('structure', layers[1].getFrameAt(0) === layers[1].getFrameAt(1), 'other layer group object identity preserved');

  // Unlink on the now-independent slot is a no-op and adds no history record.
  const queueLengthBeforeNoop = H.history.stateQueue.length;
  eqNum('structure', pub.unlinkCurrentCel(), false, 'unlink on independent slot returns false');
  eqNum('structure', H.history.stateQueue.length, queueLengthBeforeNoop, 'independent unlink records no history');

  // Paint blue on the detached A': A stays red, A' gets blue.
  layers[0].getFrameAt(1).setPixel(2, 2, BLUE);
  eqNum('structure', pixel(layers[0], 0, 1, 1), RED, 'layer 1 A keeps the pre-unlink red dot');
  eqNum('structure', pixel(layers[0], 0, 2, 2), 0, 'layer 1 A does not receive the later blue');
  eqNum('structure', pixel(layers[0], 1, 1, 1), RED, 'detached A\' keeps the red it had at unlink time');
  eqNum('structure', pixel(layers[0], 1, 2, 2), BLUE, 'detached A\' carries the new blue dot');

  // Layer 2 group still behaves as one canvas.
  layers[1].getFrameAt(1).setPixel(3, 3, GREEN);
  eqNum('structure', pixel(layers[1], 0, 3, 3), GREEN, 'layer 2 A\' edit syncs layer 2 A after layer 1 unlink');

  // Move B (index 2) to the front in every layer, like the frame list drag.
  pub.moveFrame(2, 0);
  pub.setCurrentFrameIndex(0);
  eqNum('structure', layers[0].getFrameAt(0).getPixel(0, 0), YELLOW, 'B moved to front in layer 1');
  eqNum('structure', layers[1].getFrameAt(0).getPixel(0, 0), MAGENTA, 'B moved to front in layer 2');
  // Layer 1 order: [B, A(original shared), A'(detached blue)].
  eqNum('structure', pixel(layers[0], 1, 2, 2), 0, 'after move, index 1 is original A (no blue)');
  eqNum('structure', pixel(layers[0], 2, 2, 2), BLUE, 'after move, index 2 is detached A\' (blue)');
  eqIndices('structure', pub.getLinkedFrameIndices(0, 1), [1], 'layer 1 original A is singleton after move');
  eqIndices('structure', pub.getLinkedFrameIndices(0, 2), [2], 'layer 1 detached A\' is singleton after move');
  // Layer 2 order: [B, A, A'] with A/A' still aliased at new indices 1,2.
  ok('structure', layers[1].getFrameAt(1) === layers[1].getFrameAt(2), 'layer 2 group survives the move with same Frame');
  eqIndices('structure', pub.getLinkedFrameIndices(1, 1), [1, 2], 'layer 2 group indices follow the moved slots');
  eqIndices('structure', pub.getLinkedFrameIndices(1, 2), [1, 2], 'reverse lookup after index shift');
  eqNum('structure', pixel(layers[1], 1, 3, 3), GREEN, 'moved group cel keeps its green pixel at new index 1');
  eqNum('structure', pixel(layers[1], 2, 3, 3), GREEN, 'moved group cel reads green at new index 2');

  // Delete the original A (now at index 1) in every layer.
  pub.removeFrameAt(1);
  eqNum('structure', raw.getFrameCount(), 2, 'one slot removed from the aligned timeline');
  eqNum('structure', layers[0].size(), 2, 'layer 1 keeps 2 slots');
  eqNum('structure', layers[1].size(), 2, 'layer 2 keeps 2 slots');

  // Layer 1 remaining: [B, detached A'] with all expected pixels.
  eqNum('structure', pixel(layers[0], 0, 0, 0), YELLOW, 'layer 1 slot 0 is B');
  eqNum('structure', pixel(layers[0], 1, 0, 0), RED, 'layer 1 slot 1 is detached A\' (red base)');
  eqNum('structure', pixel(layers[0], 1, 1, 1), RED, 'detached A\' keeps red dot after deletion');
  eqNum('structure', pixel(layers[0], 1, 2, 2), BLUE, 'detached A\' keeps blue dot after deletion');

  // Layer 2: deleting the earliest original member leaves the aliased survivor
  // at index 1 referencing the very same cel (no index-based re-pointing).
  eqNum('structure', pixel(layers[1], 0, 0, 0), MAGENTA, 'layer 2 slot 0 is B');
  eqNum('structure', pixel(layers[1], 1, 0, 0), CYAN, 'layer 2 survivor keeps A cyan base');
  eqNum('structure', pixel(layers[1], 1, 3, 3), GREEN, 'layer 2 survivor keeps group green dot');
  eqIndices('structure', pub.getLinkedFrameIndices(1, 1), [1], 'collapsed group reports its sole survivor');
  layers[1].getFrameAt(1).setPixel(0, 0, WHITE);
  eqNum('structure', pixel(layers[1], 1, 0, 0), WHITE, 'editing the surviving linked cel still works');

  // Deleting the earliest member of a fresh 3-member group keeps the rest linked.
  const H3 = buildHarness(load, {layers: 1, frames: 1});
  H3.pub.duplicateLinkedFrameAt(0); // [G, G]
  H3.pub.duplicateLinkedFrameAt(0); // [G, G, G]
  eqIndices('structure', H3.pub.getLinkedFrameIndices(0, 0), [0, 1, 2], 'three-member group created');
  H3.layers[0].getFrameAt(0).setPixel(0, 0, RED);
  H3.pub.removeFrameAt(0); // delete earliest slot
  eqNum('structure', H3.layers[0].size(), 2, 'earliest member deleted');
  eqIndices('structure', H3.pub.getLinkedFrameIndices(0, 0), [0, 1], 'remaining two members stay linked after earliest deletion');
  ok('structure', H3.layers[0].getFrameAt(0) === H3.layers[0].getFrameAt(1), 'surviving members share the original Frame');
  eqNum('structure', pixel(H3.layers[0], 0, 0, 0), RED, 'shared cel marker survives earliest deletion');
  H3.pub.removeFrameAt(0);
  eqIndices('structure', H3.pub.getLinkedFrameIndices(0, 0), [0], 'last survivor becomes a singleton');
  eqNum('structure', pixel(H3.layers[0], 0, 0, 0), RED, 'last survivor keeps the cel pixels');

  // Deleting a middle member of a 3-group also preserves the remaining alias.
  const H4 = buildHarness(load, {layers: 1, frames: 1});
  H4.pub.duplicateLinkedFrameAt(0);
  H4.pub.duplicateLinkedFrameAt(0);
  H4.pub.removeFrameAt(1); // middle slot
  eqIndices('structure', H4.pub.getLinkedFrameIndices(0, 0), [0, 1], 'middle deletion keeps outer members linked');
  ok('structure', H4.layers[0].getFrameAt(0) === H4.layers[0].getFrameAt(1), 'outer members still share Frame');

  // Duplicating a whole layer copies pixels independently but preserves the
  // internal link relationships of the source layer.
  const H5 = buildHarness(load, {layers: 2, frames: 2});
  H5.layers[0].getFrameAt(0).setPixel(0, 0, RED);
  H5.pub.duplicateLinkedFrameAt(0); // every layer: [A, A', B], L0 group [0,1]
  H5.pub.setCurrentLayerIndex(0);
  H5.pub.duplicateCurrentLayer();
  eqNum('structure', H5.raw.getLayers().length, 3, 'layer duplication adds one layer');
  eqNum('structure', H5.raw.getCurrentLayerIndex(), 1, 'duplicated layer is selected');
  const srcLayer = H5.layers[0];
  const cloneLayer = H5.raw.getLayerAt(1);
  eqNum('structure', cloneLayer.size(), 3, 'cloned layer has same slot count');
  ok('structure', cloneLayer.getFrameAt(0) === cloneLayer.getFrameAt(1), 'cloned layer preserves internal link alias');
  ok('structure', cloneLayer.getFrameAt(0) !== srcLayer.getFrameAt(0), 'cloned layer cels are independent objects from source');
  eqNum('structure', pixel(cloneLayer, 0, 0, 0), RED, 'cloned layer copied source pixels');
  cloneLayer.getFrameAt(0).setPixel(1, 1, BLUE);
  eqNum('structure', pixel(cloneLayer, 1, 1, 1), BLUE, 'clone internal link propagates');
  eqNum('structure', pixel(srcLayer, 0, 1, 1), 0, 'editing cloned layer does not affect source layer');
  srcLayer.getFrameAt(0).setPixel(2, 2, GREEN);
  eqNum('structure', pixel(srcLayer, 1, 2, 2), GREEN, 'source layer internal link still works');
  eqNum('structure', pixel(cloneLayer, 0, 2, 2), 0, 'editing source layer does not affect cloned layer');

  // Ordinary frame duplication inside the cloned layer gives independent pixels.
  H5.pub.setCurrentLayerIndex(1);
  H5.pub.setCurrentFrameIndex(0);
  H5.pub.duplicateFrameAt(0);
  const innerCopy = cloneLayer.getFrameAt(0);
  ok('structure', innerCopy !== cloneLayer.getFrameAt(1), 'ordinary duplicate inside clone is independent');
  innerCopy.setPixel(3, 3, MAGENTA);
  eqNum('structure', pixel(cloneLayer, 1, 3, 3), 0, 'ordinary copy mutation stays isolated from linked clone cel');

  // Pixel-identical cels across layers are never auto-merged.
  const H6 = buildHarness(load, {layers: 2, frames: 1});
  H6.layers[0].getFrameAt(0).setPixel(0, 0, RED);
  H6.layers[1].getFrameAt(0).setPixel(0, 0, RED); // identical image, different layer
  eqIndices('structure', H6.pub.getLinkedFrameIndices(0, 0), [0], 'identical pixels in layer 1 do not create a group');
  eqIndices('structure', H6.pub.getLinkedFrameIndices(1, 0), [0], 'identical pixels in layer 2 do not create a group');
  ok('structure', H6.layers[0].getFrameAt(0) !== H6.layers[1].getFrameAt(0), 'same-time-slot frames across layers stay distinct');
  H6.layers[0].getFrameAt(0).setPixel(1, 1, BLUE);
  eqNum('structure', pixel(H6.layers[1], 0, 1, 1), 0, 'cross-layer identical pixels do not propagate');

  // Two pixel-identical independent slots in one layer (ordinary duplicate).
  H6.pub.setCurrentLayerIndex(0);
  H6.pub.duplicateFrameAt(0);
  eqIndices('structure', H6.pub.getLinkedFrameIndices(0, 0), [0], 'ordinary clone (index 0) is not linked');
  eqIndices('structure', H6.pub.getLinkedFrameIndices(0, 1), [1], 'original shifted to index 1 is not linked');
  H6.layers[0].getFrameAt(0).setPixel(2, 2, GREEN);
  eqNum('structure', pixel(H6.layers[0], 1, 2, 2), 0, 'identical ordinary copies stay independent');
}

/* ------------------------------------------------------------------ */
/* roundtrip: JSON + ArrayBuffer formats, old files, load isolation    */
/* ------------------------------------------------------------------ */

async function runRoundtripGroup({load, ok, eqIndices, eqNum}) {
  const H = buildHarness(load);
  const {p, M, pub, layers, doc} = H;
  const S = p.utils.serialization;

  // Build a document with 3-member groups plus an ordinary identical pair.
  layers[0].getFrameAt(0).setPixel(0, 0, RED);
  layers[0].getFrameAt(1).setPixel(0, 0, YELLOW);
  layers[1].getFrameAt(0).setPixel(0, 0, CYAN);
  layers[1].getFrameAt(1).setPixel(0, 0, MAGENTA);

  pub.duplicateLinkedFrameAt(0); // [A,A',B]
  pub.duplicateLinkedFrameAt(1); // [A,A,A2,B] -> group [0,1,2]
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(3);
  pub.duplicateFrameAt(3);      // ordinary clone of B at index 3 -> [A,A,A2,Bc,B]
  layers[0].getFrameAt(0).setPixel(1, 1, RED);   // shared group marker
  layers[0].getFrameAt(2).setPixel(2, 2, GREEN); // same shared cel
  layers[0].getFrameAt(3).setPixel(3, 3, BLUE);  // ordinary B clone
  layers[0].getFrameAt(4).setPixel(3, 3, BLUE);  // original B (same pixels, independent)
  layers[1].getFrameAt(0).setPixel(1, 1, CYAN);

  const expectedGroups = [[0, 1, 2]];
  eqIndices('roundtrip', M.LinkedCels.getLinkGroups(layers[0])[0], [0, 1, 2], 'fixture has a 3-member group in layer 1');
  eqIndices('roundtrip', M.LinkedCels.getLinkGroups(layers[1])[0], [0, 1, 2], 'fixture has a 3-member group in layer 2');
  ok('roundtrip', JSON.stringify(M.LinkedCels.serializeGroups(doc)) ===
    JSON.stringify([expectedGroups, expectedGroups]), 'serializeGroups shape matches the two fixture layers');

  const originalPixels = allPixels(doc);

  // ---- JSON .piskel format ----
  const json = S.Serializer.serialize(doc);
  ok('roundtrip', typeof json === 'string' && json.indexOf('linkedCelGroups') !== -1,
    'JSON serialization writes linkedCelGroups metadata');
  const parsed = JSON.parse(json);
  const layer0Data = JSON.parse(parsed.piskel.layers[0]);
  ok('roundtrip', sameArray(layer0Data.linkedCelGroups[0], [0, 1, 2]),
    'JSON layer metadata records group [0,1,2]');
  ok('roundtrip', parsed.modelVersion === 2, 'model version stays 2 (old readers compatible)');

  const jsonDoc1 = await deserializeJson(p, parsed);
  const jsonDoc2 = await deserializeJson(p, JSON.parse(json));
  const jl0 = jsonDoc1.getLayerAt(0);
  const jl1 = jsonDoc1.getLayerAt(1);
  eqNum('roundtrip', jl0.size(), 5, 'JSON roundtrip preserves slot count');
  ok('roundtrip', jl0.getFrameAt(0) === jl0.getFrameAt(1) && jl0.getFrameAt(0) === jl0.getFrameAt(2),
    'JSON roundtrip restores 3-way shared cel in layer 1');
  ok('roundtrip', jl1.getFrameAt(0) === jl1.getFrameAt(2), 'JSON roundtrip restores group in layer 2');
  ok('roundtrip', jl0.getFrameAt(3) !== jl0.getFrameAt(4), 'JSON roundtrip keeps ordinary identical pair independent');
  eqIndices('roundtrip', new p.controller.piskel.PublicPiskelController(
    new p.controller.piskel.PiskelController(jsonDoc1)).getLinkedFrameIndices(0, 2),
    [0, 1, 2], 'public getLinkedFrameIndices works on a JSON-loaded document');

  const jsonPixels = allPixels(jsonDoc1);
  let jsonPixelsExact = true;
  for (let li = 0; li < originalPixels.length; li++) {
    for (let fi = 0; fi < originalPixels[li].length; fi++) {
      const a = originalPixels[li][fi];
      const b = jsonPixels[li][fi];
      if (a.length !== b.length || a.some((v, i) => v !== b[i])) {
        jsonPixelsExact = false;
      }
    }
  }
  ok('roundtrip', jsonPixelsExact, 'JSON roundtrip preserves every RGBA pixel (PNG meaning unchanged)');

  // ---- ArrayBuffer history format ----
  const buffer = S.arraybuffer.ArrayBufferSerializer.serialize(doc);
  ok('roundtrip', buffer instanceof ArrayBuffer, 'ArrayBuffer serializer returns an ArrayBuffer');
  const tail = new Uint8Array(buffer);
  const magicAt = buffer.byteLength - 8;
  ok('roundtrip', tail[magicAt] === 0x50 && tail[magicAt + 1] === 0x4c &&
    tail[magicAt + 2] === 0x4b && tail[magicAt + 3] === 0x31, 'ArrayBuffer carries PLK1 link trailer magic');

  const abDoc = await deserializeArrayBuffer(p, buffer);
  const al0 = abDoc.getLayerAt(0);
  const al1 = abDoc.getLayerAt(1);
  eqNum('roundtrip', al0.size(), 5, 'ArrayBuffer roundtrip preserves slot count');
  ok('roundtrip', al0.getFrameAt(0) === al0.getFrameAt(1) && al0.getFrameAt(0) === al0.getFrameAt(2),
    'ArrayBuffer roundtrip restores 3-way shared cel');
  ok('roundtrip', al1.getFrameAt(0) === al1.getFrameAt(1) && al1.getFrameAt(0) === al1.getFrameAt(2),
    'ArrayBuffer roundtrip restores layer 2 group');
  ok('roundtrip', al0.getFrameAt(3) !== al0.getFrameAt(4), 'ArrayBuffer roundtrip keeps ordinary pair independent');
  eqNum('roundtrip', pixel(al0, 0, 2, 2), GREEN, 'ArrayBuffer roundtrip keeps group marker pixels');
  const abPixels = allPixels(abDoc);
  let abPixelsExact = true;
  for (let li = 0; li < originalPixels.length; li++) {
    for (let fi = 0; fi < originalPixels[li].length; fi++) {
      const a = originalPixels[li][fi];
      const b = abPixels[li][fi];
      if (a.length !== b.length || a.some((v, i) => v !== b[i])) {
        abPixelsExact = false;
      }
    }
  }
  ok('roundtrip', abPixelsExact, 'ArrayBuffer roundtrip preserves every RGBA pixel');

  // ---- Load isolation between separate loads and the pre-load document ----
  ok('roundtrip', jl0.getFrameAt(0) !== jsonDoc2.getLayerAt(0).getFrameAt(0),
    'two deserializations create disjoint mutable cels');
  jl0.getFrameAt(0).setPixel(3, 0, ORANGE);
  eqNum('roundtrip', pixel(jsonDoc2.getLayerAt(0), 0, 3, 0), 0,
    'mutating one loaded document does not affect another load');
  eqNum('roundtrip', pixel(layers[0], 0, 3, 0), 0,
    'mutating a loaded document does not affect the pre-load document');

  // ---- Old JSON file without link metadata: every slot independent ----
  const oldData = JSON.parse(json);
  oldData.piskel.layers = oldData.piskel.layers.map((layerString) => {
    const layerData = JSON.parse(layerString);
    delete layerData.linkedCelGroups;
    return JSON.stringify(layerData);
  });
  const oldJsonDoc = await deserializeJson(p, oldData);
  const ol0 = oldJsonDoc.getLayerAt(0);
  ok('roundtrip', ol0.getFrames().every((frame, i, arr) => arr.some((f, j) => j !== i && f === frame) === false),
    'old JSON file: all slot Frame instances are distinct');
  const oldPub = new p.controller.piskel.PublicPiskelController(
    new p.controller.piskel.PiskelController(oldJsonDoc));
  eqIndices('roundtrip', oldPub.getLinkedFrameIndices(0, 0), [0], 'old JSON: former group slot 0 is independent');
  eqIndices('roundtrip', oldPub.getLinkedFrameIndices(0, 1), [1], 'old JSON: former group slot 1 is independent');
  eqIndices('roundtrip', oldPub.getLinkedFrameIndices(0, 3), [3], 'old JSON: identical ordinary pair stays independent (3)');
  eqIndices('roundtrip', oldPub.getLinkedFrameIndices(0, 4), [4], 'old JSON: identical ordinary pair stays independent (4)');
  eqNum('roundtrip', pixel(ol0, 0, 1, 1), RED, 'old JSON still decodes PNG pixels correctly');

  // ---- Old ArrayBuffer without trailer: every slot independent ----
  const u8 = new Uint8Array(buffer);
  const payloadLength = u8[buffer.byteLength - 4] +
    u8[buffer.byteLength - 3] * 256 +
    u8[buffer.byteLength - 2] * 65536 +
    u8[buffer.byteLength - 1] * 16777216;
  const legacyBuffer = buffer.slice(0, buffer.byteLength - (payloadLength + 8));
  const oldAbDoc = await deserializeArrayBuffer(p, legacyBuffer);
  const oa0 = oldAbDoc.getLayerAt(0);
  ok('roundtrip', oa0.getFrames().every((frame, i, arr) => arr.every((f, j) => j === i || f !== frame)),
    'legacy ArrayBuffer (no trailer): all slots distinct');
  eqNum('roundtrip', pixel(oa0, 0, 2, 2), GREEN, 'legacy ArrayBuffer still decodes pixels');

  // ---- Unlink then serialize: the split and the surviving group persist ----
  const HU = buildHarness(load, {layers: 2, frames: 2});
  HU.layers[0].getFrameAt(0).setPixel(1, 1, RED);
  HU.pub.duplicateLinkedFrameAt(0); // L0 [G,G,B] with group [0,1]; L1 grouped too
  HU.pub.setCurrentLayerIndex(0);
  HU.pub.setCurrentFrameIndex(1);
  eqNum('roundtrip', HU.pub.unlinkCurrentCel(), true, 'unlink-persist scenario splits L0 slot 1');
  HU.layers[0].getFrameAt(1).setPixel(2, 2, BLUE);

  const uJson = HU.p.utils.serialization.Serializer.serialize(HU.doc);
  const ujDoc = await deserializeJson(HU.p, JSON.parse(uJson));
  const ujL0 = ujDoc.getLayerAt(0);
  const ujL1 = ujDoc.getLayerAt(1);
  ok('roundtrip', HU.M.LinkedCels.getLinkGroups(ujL0).length === 0,
    'JSON: unlinked layer has no remaining group');
  ok('roundtrip', ujL0.getFrames().every((f, i, arr) => arr.every((g, j) => j === i || f !== g)),
    'JSON: unlinked slots are distinct Frames after reload');
  ok('roundtrip', ujL1.getFrameAt(0) === ujL1.getFrameAt(1),
    'JSON: the untouched other layer keeps its link group after an unlink');
  eqNum('roundtrip', pixel(ujL0, 0, 1, 1), RED, 'JSON: original L0 cel keeps the red at unlink time');
  eqNum('roundtrip', pixel(ujL0, 1, 1, 1), RED, 'JSON: detached cel carried the red clone');
  eqNum('roundtrip', pixel(ujL0, 1, 2, 2), BLUE, 'JSON: blue painted after unlink persists on detached cel');
  eqNum('roundtrip', pixel(ujL0, 0, 2, 2), 0, 'JSON: post-unlink blue never reaches the original cel');

  const uBuf = HU.p.utils.serialization.arraybuffer.ArrayBufferSerializer.serialize(HU.doc);
  const uaDoc = await deserializeArrayBuffer(HU.p, uBuf);
  const uaL0 = uaDoc.getLayerAt(0);
  const uaL1 = uaDoc.getLayerAt(1);
  ok('roundtrip', HU.M.LinkedCels.getLinkGroups(uaL0).length === 0,
    'ArrayBuffer: unlinked layer has no remaining group');
  ok('roundtrip', uaL1.getFrameAt(0) === uaL1.getFrameAt(1),
    'ArrayBuffer: other layer keeps its link group after an unlink');
  eqNum('roundtrip', pixel(uaL0, 1, 2, 2), BLUE, 'ArrayBuffer: post-unlink blue persists');
  eqNum('roundtrip', pixel(uaL1, 0, 1, 1), 0, 'ArrayBuffer: untouched layer pixels remain as saved');

  // ---- Format documentation exists and describes the representation ----
  const docPath = path.join(__dirname, '..', 'docs', 'linked-cels.md');
  ok('roundtrip', fs.existsSync(docPath), 'format documentation docs/linked-cels.md exists');
  if (fs.existsSync(docPath)) {
    const docText = fs.readFileSync(docPath, 'utf8');
    ok('roundtrip', docText.indexOf('linkedCelGroups') !== -1 && docText.indexOf('PLK1') !== -1,
      'documentation describes the JSON field and ArrayBuffer trailer');
  }
}

/* ------------------------------------------------------------------ */
/* history: normal replay and crossing the auto-snapshot boundary       */
/* ------------------------------------------------------------------ */

async function runHistoryGroup({load, ok, eqIndices, eqNum, undoOnce, redoOnce}) {
  // ---- Part 1: focused undo/redo of linked duplicate + stroke + unlink ----
  const H = buildHarness(load);
  const {pub, raw, history} = H;

  // History loads swap in a freshly deserialized document, so all post-undo/redo
  // reads must go through the live raw controller rather than captured layers.
  const lpix = (li, fi, x, y) => raw.getLayerAt(li).getFrameAt(fi).getPixel(x, y);
  const lident = (li, a, b) => raw.getLayerAt(li).getFrameAt(a) === raw.getLayerAt(li).getFrameAt(b);

  eqNum('history', history.stateQueue.length, 1, 'HistoryService.init saves the initial snapshot');

  pub.duplicateLinkedFrameAt(0); // state 1
  eqNum('history', history.stateQueue.length, 2, 'linked duplicate is one undo record');
  eqIndices('history', pub.getLinkedFrameIndices(0, 0), [0, 1], 'linked group live after command');

  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  strokeAt(H, 1, 1, RED); // state 2 (stroke record)
  eqNum('history', history.stateQueue.length, 3, 'pen stroke keeps its own history record');

  eqNum('history', pub.unlinkCurrentCel(), true, 'unlink is effective'); // state 3
  eqNum('history', history.stateQueue.length, 4, 'effective unlink is one undo record');
  eqIndices('history', pub.getLinkedFrameIndices(0, 1), [1], 'slot detached live');

  strokeAt(H, 2, 2, BLUE); // state 4 (blue stroke on detached slot)
  eqNum('history', history.stateQueue.length, 5, 'second stroke is its own record');
  const lenBeforeNoop = history.stateQueue.length;
  pub.unlinkCurrentCel(); // no-op on independent slot
  eqNum('history', history.stateQueue.length, lenBeforeNoop, 'no-op unlink adds no record');

  // Undo blue stroke -> checkpoint 3 (unlink applied, blue absent).
  await undoOnce(H);
  eqNum('history', history.currentIndex, 3, 'undo reaches checkpoint 3');
  eqNum('history', raw.getFrameCount(), 3, 'frame count restored');
  eqIndices('history', pub.getLinkedFrameIndices(0, 0), [0], 'undo of blue stroke keeps unlinked layer-1 A');
  eqIndices('history', pub.getLinkedFrameIndices(0, 1), [1], 'undo of blue stroke keeps detached A\'');
  eqIndices('history', pub.getLinkedFrameIndices(1, 0), [0, 1], 'layer 2 group survived');
  eqNum('history', lpix(0, 1, 1, 1), RED, 'detached A\' retains red cloned at unlink');
  eqNum('history', lpix(0, 1, 2, 2), 0, 'blue stroke undone');
  eqNum('history', raw.getCurrentLayerIndex(), 0, 'layer selection restored');
  eqNum('history', raw.getCurrentFrameIndex(), 1, 'frame selection restored to stroke slot');

  // Undo unlink -> checkpoint 2: group restored as one shared cel, red present.
  await undoOnce(H);
  eqNum('history', history.currentIndex, 2, 'undo reaches checkpoint 2');
  ok('history', lident(0, 0, 1), 'undo of unlink re-aliases the group');
  eqIndices('history', pub.getLinkedFrameIndices(0, 0), [0, 1], 'link group restored after unlink undo');
  eqNum('history', lpix(0, 0, 1, 1), RED, 'red stroke visible on restored shared cel (A)');
  eqNum('history', lpix(0, 1, 1, 1), RED, 'red stroke visible on restored shared cel (A\')');
  eqNum('history', lpix(0, 1, 2, 2), 0, 'blue stays undone');

  // Undo red stroke -> checkpoint 1: group exists, red gone.
  await undoOnce(H);
  eqNum('history', history.currentIndex, 1, 'undo reaches checkpoint 1');
  ok('history', lident(0, 0, 1), 'linked duplicate replay keeps sharing');
  eqNum('history', lpix(0, 0, 1, 1), 0, 'red stroke undone on shared cel');

  // Undo linked duplicate -> checkpoint 0 (initial snapshot).
  await undoOnce(H);
  eqNum('history', history.currentIndex, 0, 'undo reaches initial checkpoint');
  eqNum('history', raw.getFrameCount(), 2, 'linked duplicate undone restores 2 slots');
  eqIndices('history', pub.getLinkedFrameIndices(0, 0), [0], 'link group gone after undo of linked duplicate');
  eqIndices('history', pub.getLinkedFrameIndices(1, 0), [0], 'layer 2 group gone too');
  eqNum('history', raw.getCurrentFrameIndex(), 0, 'selected frame restored');
  eqNum('history', raw.getCurrentLayerIndex(), 0, 'selected layer restored');
  eqNum('history', history.stateQueue.length, 5, 'linear history queue retained while undoing');

  // Redo everything step by step through normal replay.
  await redoOnce(H); // -> 1 linked duplicate
  eqNum('history', history.currentIndex, 1, 'redo to checkpoint 1');
  eqIndices('history', pub.getLinkedFrameIndices(0, 0), [0, 1], 'redo restores link group');
  await redoOnce(H); // -> 2 red stroke
  eqNum('history', lpix(0, 1, 1, 1), RED, 'redo restores red stroke via replay');
  await redoOnce(H); // -> 3 unlink
  eqIndices('history', pub.getLinkedFrameIndices(0, 1), [1], 'redo restores unlink split');
  ok('history', !lident(0, 1, 0), 'redo unlink produces independent cel again');
  await redoOnce(H); // -> 4 blue stroke
  eqNum('history', history.currentIndex, 4, 'redo reaches latest checkpoint');
  eqNum('history', lpix(0, 1, 2, 2), BLUE, 'redo restores blue stroke on detached slot');
  eqNum('history', lpix(0, 0, 2, 2), 0, 'blue stays isolated from layer 1 A');
  eqNum('history', lpix(0, 0, 1, 1), RED, 'red remains on A after redo');

  // ---- Part 2: cross the SNAPSHOT_PERIOD (50) automatic snapshot ----
  const H9 = buildHarness(load);
  const {pub: pub9, raw: raw9, history: h9} = H9;
  const lpix9 = (li, fi, x, y) => raw9.getLayerAt(li).getFrameAt(fi).getPixel(x, y);
  const lident9 = (li, a, b) => raw9.getLayerAt(li).getFrameAt(a) === raw9.getLayerAt(li).getFrameAt(b);

  // 47 filler stroke records on the initial slot (coordinate (0,0) only).
  const fillerColors = [RED, GREEN, BLUE, CYAN, YELLOW];
  pub9.setCurrentLayerIndex(0);
  pub9.setCurrentFrameIndex(0);
  for (let i = 0; i < 47; i++) {
    H9.c.pskl.app.selectedColorsService.getPrimaryColor = () => fillerColors[i % fillerColors.length];
    H9.pen.applyToolAt(0, 0, raw9.getCurrentFrame(), H9.overlay, {});
    H9.pen.releaseToolAt(0, 0, raw9.getCurrentFrame(), H9.overlay, {});
  }
  eqNum('history', h9.currentIndex, 47, '47 filler states recorded');
  ok('history', !!h9.stateQueue[0].piskel, 'initial state is a snapshot');
  ok('history', !h9.stateQueue[47].piskel, 'filler state 47 is a plain replay state');

  pub9.duplicateLinkedFrameAt(0); // state 48: link group
  eqNum('history', h9.currentIndex, 48, 'linked duplicate is state 48');
  strokeAt(H9, 1, 1, RED);  // state 49
  strokeAt(H9, 2, 2, GREEN); // state 50 -> automatic snapshot (50 % 50 === 0)

  eqNum('history', h9.currentIndex, 50, 'sequence reaches the auto-snapshot boundary');
  eqNum('history', h9.stateQueue.length, 51, 'history queue has 51 states');
  ok('history', !!h9.stateQueue[50].piskel, 'state 50 carries an automatic ArrayBuffer snapshot with links');
  eqIndices('history', pub9.getLinkedFrameIndices(0, 0), [0, 1], 'boundary document has layer 1 group');
  eqIndices('history', pub9.getLinkedFrameIndices(1, 0), [0, 1], 'boundary document has layer 2 group');
  eqNum('history', lpix9(0, 0, 1, 1), RED, 'boundary red marker');
  eqNum('history', lpix9(0, 0, 2, 2), GREEN, 'boundary green marker');

  // Undo all 50 steps: reconstruction repeatedly uses the initial snapshot and
  // long replay chains, crossing the whole linear history.
  let undoSteps = 0;
  while (h9.currentIndex > 0) {
    await undoOnce(H9);
    undoSteps++;
  }
  eqNum('history', undoSteps, 50, '50 undo steps executed across the snapshot boundary');
  eqNum('history', h9.currentIndex, 0, 'undo sweep lands on initial checkpoint');
  eqNum('history', raw9.getFrameCount(), 2, 'initial frame count restored after sweep');
  eqIndices('history', pub9.getLinkedFrameIndices(0, 0), [0], 'all link groups gone after full undo');
  eqIndices('history', pub9.getLinkedFrameIndices(1, 0), [0], 'layer 2 links gone after full undo');
  eqNum('history', lpix9(0, 0, 1, 1), 0, 'feature red undone');
  eqNum('history', lpix9(0, 0, 2, 2), 0, 'feature green undone');
  eqNum('history', lpix9(0, 0, 0, 0), 0, 'initial snapshot pixels restored (fillers undone)');
  eqNum('history', raw9.getCurrentFrameIndex(), 0, 'selection restored to frame 0 after full undo');
  eqNum('history', h9.stateQueue.length, 51, 'linear history is not truncated by undo');

  // Redo all 50 steps; the final step lands directly on the state-50 snapshot,
  // which must restore pixels, link groups AND selection.
  let redoSteps = 0;
  while (h9.currentIndex < 50) {
    await redoOnce(H9);
    redoSteps++;
  }
  eqNum('history', redoSteps, 50, '50 redo steps executed');
  eqNum('history', h9.currentIndex, 50, 'redo sweep reaches auto-snapshot checkpoint');
  eqNum('history', raw9.getFrameCount(), 3, 'frame count restored via snapshot/replay');
  ok('history', lident9(0, 0, 1), 'redo restores layer 1 shared cel identity');
  ok('history', lident9(1, 0, 1), 'redo restores layer 2 shared cel identity');
  eqIndices('history', pub9.getLinkedFrameIndices(0, 0), [0, 1], 'redo restores layer 1 link group');
  eqIndices('history', pub9.getLinkedFrameIndices(1, 0), [0, 1], 'redo restores layer 2 link group');
  eqNum('history', lpix9(0, 0, 1, 1), RED, 'redo restores red on shared cel');
  eqNum('history', lpix9(0, 1, 1, 1), RED, 'redo restores red on linked member');
  eqNum('history', lpix9(0, 0, 2, 2), GREEN, 'redo restores green on shared cel');
  eqNum('history', lpix9(0, 1, 2, 2), GREEN, 'redo restores green on linked member');
  eqNum('history', lpix9(0, 0, 0, 0), fillerColors[46 % fillerColors.length],
    'redo restores the last filler stroke color carried by the auto snapshot');
  eqNum('history', raw9.getCurrentLayerIndex(), 0, 'layer selection restored across snapshot');
  eqNum('history', raw9.getCurrentFrameIndex(), 1, 'frame selection restored across auto snapshot');
}

module.exports = {run};
