/**
 * End-to-end linked-cels walkthrough for the task's two-layer story.
 *
 * Run with: node task_support/run.cjs target
 * (or directly: node -e "require('./examples/linked-cels.cjs').run({load:require('./task_support/platform.cjs').load, check:(g,c,m)=>{if(!c)throw new Error(m);console.log('  ok -',m);}})")
 *
 * Uses the real production PublicPiskelController / model / SimplePen classes
 * loaded by task_support/platform.cjs. Prints every step's slot pixels and
 * linked indices and asserts the story invariants through check('example', ...).
 */
'use strict';

const RED = 0xff0000ff;
const BLUE = 0xffff0000;
const GREEN = 0xff00ff00;
const CYAN = 0xff00ffff;
const YELLOW = 0xffffff00;
const MAGENTA = 0xffff00ff;
const WHITE = 0xffffffff;
const ORANGE = 0xff0088ff;

const HEX = (v) => ('00000000' + (v >>> 0).toString(16)).slice(-8);
const KEY_POINTS = [[0, 0], [1, 1], [2, 2], [3, 3]];

async function run({load, check}) {
  const ok = (condition, message) => check('example', Boolean(condition), message);

  const c = load();
  const p = c.pskl;
  const M = p.model;
  const W = 4;
  const H = 4;

  // Two layers, each with slots A (index 0) and B (index 1), with distinct
  // recognizable base pixels.
  const layer1A = new M.Frame(W, H);
  layer1A.setPixel(0, 0, RED);
  const layer1B = new M.Frame(W, H);
  layer1B.setPixel(0, 0, YELLOW);
  const layer2A = new M.Frame(W, H);
  layer2A.setPixel(0, 0, CYAN);
  const layer2B = new M.Frame(W, H);
  layer2B.setPixel(0, 0, MAGENTA);

  const layer1 = M.Layer.fromFrames('Layer 1', [layer1A, layer1B]);
  const layer2 = M.Layer.fromFrames('Layer 2', [layer2A, layer2B]);
  const doc = M.Piskel.fromLayers([layer1, layer2], 12, new M.piskel.Descriptor('Linked cels example', ''));

  const raw = new p.controller.piskel.PiskelController(doc);
  const pub = new p.controller.piskel.PublicPiskelController(raw);
  p.app.piskelController = pub;
  pub.init();
  // Real history wiring (the public commands record the same REPLAY states as
  // the editor); the walkthrough itself does not undo.
  const history = new p.service.HistoryService(pub);
  history.init();

  const pen = new p.tools.drawing.SimplePen();
  const overlay = new M.Frame(W, H);

  /** Paint through the real SimplePen apply/release path (release applies the
   *  stroke to the current frame and records the original stroke history). */
  function paint(col, row, color) {
    p.app.selectedColorsService.getPrimaryColor = () => color;
    const frame = raw.getCurrentFrame();
    pen.applyToolAt(col, row, frame, overlay, {});
    pen.releaseToolAt(col, row, frame, overlay, {});
  }

  /** Print every slot's key pixels and its linked indices for both layers. */
  function dump(stepLabel) {
    console.log('\n=== ' + stepLabel + ' ===');
    const report = [];
    [layer1, layer2].forEach((layer, li) => {
      const lines = [];
      layer.getFrames().forEach((frame, fi) => {
        const indices = pub.getLinkedFrameIndices(li, fi);
        const pixels = KEY_POINTS.map(([x, y]) => HEX(frame.getPixel(x, y))).join(' ');
        lines.push('  L' + (li + 1) + ' slot#' + fi +
          ' linked=[' + indices.join(',') + '] pixels@(0,0),(1,1),(2,2),(3,3)=[' + pixels + ']');
        report.push({layer: li, slot: fi, indices, pixels: KEY_POINTS.map(([x, y]) => frame.getPixel(x, y))});
      });
      console.log('Layer ' + (li + 1) + ' ("' + layer.getName() + '"), ' + layer.size() + ' slots:');
      lines.forEach((l) => console.log(l));
    });
    console.log('  selected: layer ' + raw.getCurrentLayerIndex() + ' slot ' + raw.getCurrentFrameIndex());
    return report;
  }

  const pixel = (li, fi, x, y) => raw.getLayerAt(li).getFrameAt(fi).getPixel(x, y);
  const sameGroup = (li, a, b) => raw.getLayerAt(li).getFrameAt(a) === raw.getLayerAt(li).getFrameAt(b);

  dump('Step 0: initial two layers, slots A and B (all independent)');
  ok(JSON.stringify(pub.getLinkedFrameIndices(0, 0)) === '[0]', 'initial Layer 1 A is independent');
  ok(JSON.stringify(pub.getLinkedFrameIndices(1, 0)) === '[0]', 'initial Layer 2 A is independent');

  // Step 1: linked duplicate of A (index 0) -> A, A', B in each layer.
  pub.duplicateLinkedFrameAt(0);
  dump('Step 1: duplicateLinkedFrameAt(0) -> A, A\', B; new slot selected');
  ok(raw.getFrameCount() === 3, 'timeline now has 3 slots per layer');
  ok(raw.getCurrentFrameIndex() === 1, 'the new linked slot A\' is selected');
  ok(JSON.stringify(pub.getLinkedFrameIndices(0, 0)) === '[0,1]', 'Layer 1 A/A\' share a group');
  ok(JSON.stringify(pub.getLinkedFrameIndices(1, 0)) === '[0,1]', 'Layer 2 A/A\' share their own group');
  ok(sameGroup(0, 0, 1), 'Layer 1 slots 0 and 1 are the same mutable Frame');
  ok(sameGroup(1, 0, 1), 'Layer 2 slots 0 and 1 are the same mutable Frame');
  ok(!sameGroup(0, 0, 0) || raw.getLayerAt(0).getFrameAt(0) !== raw.getLayerAt(1).getFrameAt(0),
    'the two layers never share a cel');

  // Step 2: draw a red dot on Layer 1 A' (selected slot 1).
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  paint(1, 1, RED);
  dump('Step 2: paint red at (1,1) on Layer 1 A\'');
  ok(pixel(0, 0, 1, 1) === RED, 'Layer 1 A shows the red stroke immediately');
  ok(pixel(0, 1, 1, 1) === RED, 'Layer 1 A\' has the red stroke');
  ok(pixel(1, 0, 1, 1) === 0, 'Layer 2 A is unchanged by Layer 1 drawing');
  ok(pixel(1, 1, 1, 1) === 0, 'Layer 2 A\' is unchanged too');

  // Step 3: unlink only Layer 1 A', then paint blue on it.
  const unlinked = pub.unlinkCurrentCel();
  paint(2, 2, BLUE);
  dump('Step 3: unlinkCurrentCel() on Layer 1 A\', then paint blue at (2,2)');
  ok(unlinked === true, 'unlinkCurrentCel reports a split');
  ok(JSON.stringify(pub.getLinkedFrameIndices(0, 0)) === '[0]', 'Layer 1 A is alone in its group');
  ok(JSON.stringify(pub.getLinkedFrameIndices(0, 1)) === '[1]', 'Layer 1 A\' is now an independent slot');
  ok(!sameGroup(0, 0, 1), 'Layer 1 A and A\' no longer share a Frame');
  ok(pixel(0, 0, 1, 1) === RED, 'Layer 1 A keeps the red dot');
  ok(pixel(0, 0, 2, 2) === 0, 'Layer 1 A does not get the later blue dot');
  ok(pixel(0, 1, 1, 1) === RED, 'detached A\' keeps the red it had at unlink');
  ok(pixel(0, 1, 2, 2) === BLUE, 'detached A\' carries the new blue dot');
  ok(JSON.stringify(pub.getLinkedFrameIndices(1, 0)) === '[0,1]', 'Layer 2 A/A\' remain linked');
  ok(sameGroup(1, 0, 1), 'Layer 2 group still shares one Frame');

  // Step 4: editing Layer 2 A' confirms its group still syncs (and Layer 1 stays out).
  pub.setCurrentLayerIndex(1);
  pub.setCurrentFrameIndex(1);
  paint(3, 3, GREEN);
  dump('Step 4: paint green at (3,3) on Layer 2 A\' (still linked)');
  ok(pixel(1, 0, 3, 3) === GREEN, 'Layer 2 A syncs the green stroke');
  ok(pixel(1, 1, 3, 3) === GREEN, 'Layer 2 A\' has the green stroke');
  ok(pixel(0, 0, 3, 3) === 0 && pixel(0, 1, 3, 3) === 0, 'Layer 1 slots are unaffected by Layer 2 drawing');

  // Step 5: move B (index 2) to the front in every layer.
  pub.setCurrentLayerIndex(0);
  pub.moveFrame(2, 0);
  pub.setCurrentFrameIndex(0);
  dump('Step 5: moveFrame(2,0) moves B to the front; order is now B, A, A\'');
  ok(pixel(0, 0, 0, 0) === YELLOW, 'Layer 1 front slot is B (yellow)');
  ok(pixel(1, 0, 0, 0) === MAGENTA, 'Layer 2 front slot is B (magenta)');
  ok(JSON.stringify(pub.getLinkedFrameIndices(1, 1)) === '[1,2]',
    'Layer 2 A/A\' are now at indices 1 and 2 and still linked');
  ok(sameGroup(1, 1, 2), 'Layer 2 group identity survives the move');
  ok(pixel(1, 1, 3, 3) === GREEN && pixel(1, 2, 3, 3) === GREEN, 'moved Layer 2 group keeps green on both slots');
  ok(pixel(0, 1, 2, 2) === 0 && pixel(0, 2, 2, 2) === BLUE,
    'Layer 1 order is [B, original A (no blue), detached A\' (blue)]');

  // Step 6: delete the original A, now at index 1 in every layer.
  pub.removeFrameAt(1);
  dump('Step 6: removeFrameAt(1) deletes the original A; remaining slots are B and the A survivor(s)');
  ok(raw.getFrameCount() === 2, 'timeline back to 2 slots per layer');
  ok(pixel(0, 0, 0, 0) === YELLOW, 'Layer 1 slot 0 is still B');
  ok(pixel(0, 1, 1, 1) === RED && pixel(0, 1, 2, 2) === BLUE,
    'Layer 1 slot 1 is the detached A\' with red+blue');
  ok(pixel(1, 0, 0, 0) === MAGENTA, 'Layer 2 slot 0 is still B');
  ok(pixel(1, 1, 0, 0) === CYAN && pixel(1, 1, 3, 3) === GREEN,
    'Layer 2 surviving A\' keeps the shared cel pixels (cyan+green) after the earliest member was deleted');
  ok(JSON.stringify(pub.getLinkedFrameIndices(1, 1)) === '[1]',
    'Layer 2 group collapsed to its surviving member, still pointing at the same cel');

  // Step 7: edit the remaining slots; the relationship meaning still holds.
  pub.setCurrentLayerIndex(1);
  pub.setCurrentFrameIndex(1);
  paint(0, 0, WHITE);
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  paint(3, 3, ORANGE);
  dump('Step 7: edit remaining slots (Layer 2 survivor -> white at (0,0); Layer 1 A\' -> orange at (3,3))');
  ok(pixel(1, 1, 0, 0) === WHITE, 'Layer 2 surviving cel accepts new edits');
  ok(pixel(0, 1, 3, 3) === ORANGE, 'Layer 1 detached A\' accepts new edits');
  ok(history.stateQueue.length >= 8, 'commands and strokes all recorded in the linear history');

  console.log('\nEXAMPLE_OK: two-layer linked-cel story completed with ' +
    history.stateQueue.length + ' history states');
}

module.exports = {run};

// Allow direct execution for manual inspection.
if (require.main === module) {
  const {load} = require('../task_support/platform.cjs');
  run({
    load,
    check(group, condition, message) {
      if (!condition) {
        throw new Error('[' + group + '] check failed: ' + message);
      }
      console.log('  check ok (' + group + '): ' + message);
    }
  }).catch((error) => {
    console.error(error);
    process.exitCode = 1;
  });
}
