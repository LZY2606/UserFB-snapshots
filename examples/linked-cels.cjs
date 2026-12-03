/**
 * Linked cels — guided end-to-end example.
 *
 * Drives the REAL public controller (PublicPiskelController + the production
 * model/serialization-independent editing paths and a real SimplePen stroke)
 * through the two-layer scenario from the task description:
 *
 *   two layers each with slots A, B
 *   -> linked-duplicate A            : A, A', B   (each layer own group)
 *   -> paint red in layer 0's A'     : layer 0 A syncs, layer 1 unchanged
 *   -> unlink layer 0's A' + paint blue : layer 0 A stays red;
 *                                        layer 1 A <-> A' still linked
 *   -> move B to front, delete original A, edit the remaining slots
 *   -> linkage semantics survive the index reshuffle
 *
 * Run via the driver:  node task_support/run.cjs target
 * Or directly:         node examples/linked-cels.cjs
 *
 * Exports async run({load, check}); every assertion uses group 'example'.
 */
'use strict';

function rgba(r, g, b, a) {
  a = (a === undefined) ? 255 : a;
  return ((((a >>> 0) << 24) | ((b & 255) << 16) | ((g & 255) << 8) | (r & 255)) >>> 0);
}
const RED = rgba(255, 0, 0);
const GREEN = rgba(0, 200, 0);
const BLUE = rgba(0, 0, 255);
const AMBER = rgba(255, 170, 0);
const CYAN = rgba(0, 220, 220);
const MAGENTA = rgba(255, 0, 255);

const HEX = (v) => (v >>> 0).toString(16).padStart(8, '0');

function buildScenario(load) {
  const c = load();
  const p = c.pskl;
  const M = p.model;
  const W = 4;
  const H = 4;

  const makeFrame = (pixels) => {
    const f = new M.Frame(W, H);
    (pixels || []).forEach(([x, y, color]) => f.setPixel(x, y, color));
    return f;
  };

  // Layer 0 "Ink": A carries a red seed pixel at (0,0); B is empty.
  const ink = M.Layer.fromFrames('Ink', [
    makeFrame([[0, 0, RED]]),
    makeFrame([])
  ]);
  // Layer 1 "Paint": A carries a green seed pixel at (0,0); B is empty.
  const paint = M.Layer.fromFrames('Paint', [
    makeFrame([[0, 0, GREEN]]),
    makeFrame([])
  ]);

  const doc = M.Piskel.fromLayers([ink, paint], 12,
    new M.piskel.Descriptor('Linked cels example', ''));
  const raw = new p.controller.piskel.PiskelController(doc);
  const pub = new p.controller.piskel.PublicPiskelController(raw);
  c.pskl.app.piskelController = pub;
  pub.init();

  const history = new p.service.HistoryService(pub);
  history.init();

  const pen = new p.tools.drawing.SimplePen();
  const overlay = { setPixel() {} };

  return {
    c, p, M, doc, raw, pub, h: history, pen, overlay, W, H,
    layerCount: 2,
    setPrimary(color) {
      c.pskl.app.selectedColorsService.getPrimaryColor = () => color;
    },
    stroke(layerIndex, frameIndex, x, y, color) {
      pub.setCurrentLayerIndex(layerIndex);
      pub.setCurrentFrameIndex(frameIndex);
      this.setPrimary(color);
      const frame = raw.getLayerAt(layerIndex).getFrameAt(frameIndex);
      pen.applyToolAt(x, y, frame, overlay, {});
      pen.releaseToolAt(x, y, frame, overlay, {});
    },
    indices(layerIndex, frameIndex) {
      return pub.getLinkedFrameIndices(layerIndex, frameIndex);
    },
    pixel(layerIndex, frameIndex, x, y) {
      return raw.getLayerAt(layerIndex).getFrameAt(frameIndex).getPixel(x, y);
    }
  };
}

/** Print every slot's pixel grid (RGBA uint32 hex rows) and link indices. */
function dumpStep(e, stepTitle) {
  console.log('');
  console.log('============================================================');
  console.log('STEP ' + stepTitle);
  console.log('============================================================');
  const layers = e.raw.getLayers();
  layers.forEach((layer, li) => {
    console.log(' Layer ' + li + ' "' + layer.getName() + '"  slots=' + layer.size() +
      '  selectedLayer=' + e.raw.currentLayerIndex);
    layer.getFrames().forEach((frame, fi) => {
      const indices = e.indices(li, fi);
      const linked = !!frame.linkGroup;
      console.log('   slot ' + fi + '  linkedIndices=' + JSON.stringify(indices) +
        (linked ? '  [shared cel ' + frame.linkGroup.id.slice(-6) + ']' : '  [independent]') +
        '  selected=' + (e.raw.currentLayerIndex === li && e.raw.currentFrameIndex === fi));
      for (let y = 0; y < e.H; y++) {
        const row = [];
        for (let x = 0; x < e.W; x++) {
          row.push(HEX(frame.getPixel(x, y)));
        }
        console.log('      ' + row.join(' '));
      }
    });
  });
  console.log(' selection -> layer ' + e.raw.currentLayerIndex + ', frame ' + e.raw.currentFrameIndex +
    ' ; history states=' + e.h.stateQueue.length);
}

async function run({load, check}) {
  const e = buildScenario(load);
  const {pub, raw, h} = e;
  const ck = (condition, message) => check('example', !!condition, message);

  // ---- Step 0: initial two layers, slots A and B -----------------------
  dumpStep(e, '0 — initial document: two layers, each with A and B');
  ck(raw.getFrameCount() === 2, 'initial time-slot count is 2 per layer');
  ck(JSON.stringify(e.indices(0, 0)) === '[0]' && JSON.stringify(e.indices(1, 0)) === '[0]',
    'initial slots are all independent');
  ck(e.pixel(0, 0, 0, 0) === RED && e.pixel(1, 0, 0, 0) === GREEN,
    'layer A seed pixels are red (Ink) and green (Paint)');

  // ---- Step 1: linked-duplicate A -> A, A', B in every layer -----------
  pub.duplicateLinkedFrameAt(0);
  dumpStep(e, '1 — duplicateLinkedFrameAt(0): each layer is now A, A\', B; new A\' selected');
  ck(raw.getFrameCount() === 3, 'linked duplicate inserts one slot in every aligned layer');
  ck(raw.currentFrameIndex === 1 && raw.currentLayerIndex === 0, 'the new slot A\' (index 1) is selected');
  ck(JSON.stringify(e.indices(0, 0)) === '[0,1]' && JSON.stringify(e.indices(0, 1)) === '[0,1]',
    'Ink layer A and A\' report linked indices [0,1]');
  ck(JSON.stringify(e.indices(0, 2)) === '[2]', 'Ink layer B stays independent at index 2');
  ck(JSON.stringify(e.indices(1, 0)) === '[0,1]' && JSON.stringify(e.indices(1, 1)) === '[0,1]',
    'Paint layer has its own A/A\' group [0,1]');
  ck(raw.getLayerAt(0).getFrameAt(0).pixels === raw.getLayerAt(0).getFrameAt(1).pixels,
    'Ink A and A\' share the exact mutable pixel buffer');
  ck(raw.getLayerAt(1).getFrameAt(0).pixels === raw.getLayerAt(1).getFrameAt(1).pixels &&
    raw.getLayerAt(0).getFrameAt(0).pixels !== raw.getLayerAt(1).getFrameAt(0).pixels,
    'Paint group shares its own buffer, distinct from Ink group');
  ck(h.stateQueue.length === 2, 'linked duplicate added exactly one history record (init snapshot + 1)');

  // ---- Step 2: paint red dot in Ink A' -> Ink A syncs; Paint unchanged -
  e.stroke(0, 1, 1, 1, RED);
  dumpStep(e, '2 — draw a red dot at (1,1) on Ink A\' (real SimplePen stroke)');
  ck(e.pixel(0, 1, 1, 1) === RED, 'red dot lands on Ink A\'');
  ck(e.pixel(0, 0, 1, 1) === RED, 'Ink A immediately shows the same red dot (shared canvas)');
  ck(e.pixel(1, 0, 1, 1) === 0 && e.pixel(1, 1, 1, 1) === 0,
    'Paint layer A/A\' are untouched by the Ink stroke');
  ck(h.stateQueue.length === 3, 'the pen stroke added its original stroke history record');

  // ---- Step 3: unlink Ink A', paint blue; Ink A stays red; Paint linked -
  ck(pub.unlinkCurrentCel() === true, 'unlinkCurrentCel splits the selected Ink A\'');
  ck(h.stateQueue.length === 4, 'valid unlink added exactly one history record');
  ck(pub.unlinkCurrentCel() === false && h.stateQueue.length === 4,
    'calling unlink again on the now-independent A\' is a no-op with no history record');

  e.stroke(0, 1, 2, 2, BLUE);
  dumpStep(e, '3 — unlink Ink A\' then paint a blue dot at (2,2) on it');
  ck(JSON.stringify(e.indices(0, 1)) === '[1]', 'Ink A\' is now an independent slot');
  ck(JSON.stringify(e.indices(0, 0)) === '[0]', 'Ink A remains (singleton) group member at index 0');
  ck(raw.getLayerAt(0).getFrameAt(0).pixels !== raw.getLayerAt(0).getFrameAt(1).pixels,
    'Ink A and A\' no longer share a buffer');
  ck(e.pixel(0, 0, 1, 1) === RED && e.pixel(0, 0, 2, 2) === 0,
    'Ink A keeps the red dot and never receives the later blue dot');
  ck(e.pixel(0, 1, 1, 1) === RED && e.pixel(0, 1, 2, 2) === BLUE,
    'unlinked Ink A\' keeps the red pixels copied at unlink time plus its new blue dot');

  // Paint Paint A to prove Paint A <-> A' are still linked after Ink unlink.
  e.stroke(1, 0, 1, 1, AMBER);
  dumpStep(e, '3b — paint an amber dot at (1,1) on Paint A (Ink unlink must not affect Paint)');
  ck(e.pixel(1, 0, 1, 1) === AMBER && e.pixel(1, 1, 1, 1) === AMBER,
    'Paint A and A\' still sync through their own linked group');
  ck(e.pixel(0, 0, 1, 1) === RED && e.pixel(0, 1, 2, 2) === BLUE,
    'Ink layer state is unaffected by the Paint stroke');
  ck(JSON.stringify(e.indices(1, 0)) === '[0,1]' && JSON.stringify(e.indices(1, 1)) === '[0,1]',
    'Paint linkage indices remain [0,1]');

  // ---- Step 4: move B (index 2) to the front -> [B, A, A'] ------------
  pub.setCurrentLayerIndex(0); // back to the Ink layer used by the narrative
  pub.moveFrame(2, 0);
  pub.setCurrentFrameIndex(0); // selection follows the moved tile, as the frame list does
  dumpStep(e, '4 — move B from index 2 to front: order is now B, A, A\' in each layer');
  ck(raw.getFrameCount() === 3, 'move does not change slot count');
  ck(e.pixel(0, 0, 0, 0) === 0 && e.pixel(1, 0, 0, 0) === 0,
    'slot 0 is B (empty seed pixels)');
  ck(e.pixel(0, 1, 0, 0) === RED && e.pixel(0, 1, 1, 1) === RED,
    'Ink original A moved to index 1 carrying its red pixels');
  ck(e.pixel(0, 2, 2, 2) === BLUE, 'Ink unlinked A\' moved to index 2 carrying its blue dot');
  ck(e.pixel(1, 1, 0, 0) === GREEN && e.pixel(1, 1, 1, 1) === AMBER,
    'Paint original A moved to index 1 carrying green seed + amber dot');
  ck(e.pixel(1, 2, 1, 1) === AMBER, 'Paint A\' moved to index 2 and stays synced');
  ck(JSON.stringify(e.indices(0, 1)) === '[1]' && JSON.stringify(e.indices(0, 2)) === '[2]',
    'Ink indices after move: A singleton at 1, independent A\' at 2');
  ck(JSON.stringify(e.indices(1, 1)) === '[1,2]' && JSON.stringify(e.indices(1, 2)) === '[1,2]',
    'Paint group indices follow the slots to [1,2] after the move');
  ck(raw.getLayerAt(1).getFrameAt(1).pixels === raw.getLayerAt(1).getFrameAt(2).pixels,
    'Paint A/A\' still share the same buffer after the index shuffle');

  // ---- Step 5: delete the original A (now index 1) ---------------------
  pub.removeFrameAt(1);
  dumpStep(e, '5 — delete original A at index 1 in every aligned layer: [B, A\'] remains');
  ck(raw.getFrameCount() === 2 && raw.getLayerAt(0).size() === 2 && raw.getLayerAt(1).size() === 2,
    'deletion keeps slot counts aligned across layers');
  ck(e.pixel(0, 1, 2, 2) === BLUE && e.pixel(0, 1, 1, 1) === RED,
    'Ink surviving A\' (now index 1) keeps its red+blue pixels');
  ck(e.pixel(1, 1, 1, 1) === AMBER && e.pixel(1, 1, 0, 0) === GREEN,
    'Paint surviving A\' (now index 1) keeps the shared group cel pixels');
  ck(JSON.stringify(e.indices(0, 1)) === '[1]' && JSON.stringify(e.indices(1, 1)) === '[1]',
    'survivors report their new sole index after deletion (no stale index pointing at another cel)');

  // ---- Step 6: edit the remaining slots; relations hold by cel identity -
  e.stroke(1, 1, 2, 2, CYAN);
  e.stroke(0, 1, 0, 1, MAGENTA);
  dumpStep(e, '6 — edit the remaining slots: cyan on Paint A\', magenta on Ink A\'');
  ck(e.pixel(1, 1, 2, 2) === CYAN, 'Paint surviving cel accepts new edits after group member deletion');
  ck(e.pixel(0, 1, 0, 1) === MAGENTA, 'Ink independent surviving slot accepts new edits');
  ck(e.pixel(0, 1, 2, 2) === BLUE && e.pixel(1, 1, 2, 2) === CYAN,
    'the two layers\' remaining cels stay fully isolated');
  ck(h.stateQueue.length >= 8, 'all link/stroke/unlink operations remain in the linear history queue');

  console.log('');
  console.log('EXAMPLE_DONE: the two-layer linked-cel scenario completed with all checks passing.');
}

module.exports = {run};

/* Direct execution: node examples/linked-cels.cjs */
if (require.main === module) {
  const {load} = require('../task_support/platform.cjs');
  let checks = 0;
  run({
    load,
    check(group, condition, message) {
      if (group !== 'example') {
        throw new Error('unexpected group ' + group);
      }
      if (typeof condition !== 'boolean') {
        throw new Error('check condition must be boolean: ' + message);
      }
      if (!condition) {
        console.error('FAIL [' + group + '] ' + message);
        process.exit(1);
      }
      checks++;
      console.log('  ok [' + group + '] ' + message);
    }
  }).then(() => {
    console.log('LINKED_CELS_EXAMPLE_OK checks=' + checks);
  }).catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
