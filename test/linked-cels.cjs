/**
 * Linked cels feature tests.
 *
 * Run through the task driver:  node task_support/run.cjs target
 * Or directly:                    node test/linked-cels.cjs
 *
 * Exports async run({load, check}) where check(group, condition, message) is
 * provided by the driver. Groups: edit, structure, roundtrip, history.
 *
 * The `load` factory comes from task_support/platform.cjs and loads the real
 * production classes in a Node VM with the RGBA canvas/PNG/event boundary.
 */
'use strict';

// RGBA8 integer encoding used by pskl.model.Frame (low byte = red).
function rgba(r, g, b, a) {
  a = (a === undefined) ? 255 : a;
  return ((((a >>> 0) << 24) | ((b & 255) << 16) | ((g & 255) << 8) | (r & 255)) >>> 0);
}
const RED = rgba(255, 0, 0);       // 0xff0000ff
const GREEN = rgba(0, 255, 0);     // 0xff00ff00
const BLUE = rgba(0, 0, 255);      // 0xffff0000
const AMBER = rgba(255, 170, 0);   // 0xff00aaff
const MAGENTA = rgba(255, 0, 255); // 0xff00ffff
const CYAN = rgba(0, 220, 220);    // 0xffdcdc00

const tick = () => new Promise((resolve) => setImmediate(() => setImmediate(resolve)));

const eqArray = (a, b) => JSON.stringify(a) === JSON.stringify(b);

/**
 * Build a fresh production environment: real Piskel model, raw + public
 * controllers, optionally a HistoryService, and a SimplePen wired to the
 * platform color/pen services.
 *
 * opts.seeds[layerIndex][frameIndex] = [[x, y, colorInt], ...] initial pixels.
 */
function buildEnv(load, opts) {
  opts = opts || {};
  const c = load();
  const p = c.pskl;
  const M = p.model;
  const width = opts.width || 4;
  const height = opts.height || 4;
  const layerCount = (opts.layers === undefined) ? 2 : opts.layers;
  const frameCount = (opts.frames === undefined) ? 2 : opts.frames;
  const seeds = opts.seeds || null;

  const layers = [];
  for (let li = 0; li < layerCount; li++) {
    const frames = [];
    for (let fi = 0; fi < frameCount; fi++) {
      const frame = new M.Frame(width, height);
      const frameSeeds = seeds && seeds[li] && seeds[li][fi];
      if (frameSeeds) {
        frameSeeds.forEach(([x, y, color]) => frame.setPixel(x, y, color));
      }
      frames.push(frame);
    }
    layers.push(M.Layer.fromFrames('Layer ' + (li + 1), frames));
  }

  const doc = M.Piskel.fromLayers(layers, 12, new M.piskel.Descriptor('LinkedCelsTest', ''));
  const raw = new p.controller.piskel.PiskelController(doc);
  const pub = new p.controller.piskel.PublicPiskelController(raw);
  c.pskl.app.piskelController = pub;
  pub.init();

  let history = null;
  if (opts.history !== false) {
    history = new p.service.HistoryService(pub);
    history.init();
  }

  const pen = new p.tools.drawing.SimplePen();
  const overlay = { setPixel() {} };

  return {
    c, p, M, doc, raw, pub, h: history, pen, overlay, width, height,
    tick,
    setPrimary(color) {
      c.pskl.app.selectedColorsService.getPrimaryColor = () => color;
    },
    /** Drive the real SimplePen press+release path (records a stroke state when history exists). */
    stroke(frame, col, row, color) {
      this.setPrimary(color);
      pen.applyToolAt(col, row, frame, overlay, {});
      pen.releaseToolAt(col, row, frame, overlay, {});
    },
    frame(li, fi) {
      return raw.getLayerAt(li).getFrameAt(fi);
    },
    pixel(li, fi, x, y) {
      return this.frame(li, fi).getPixel(x, y);
    },
    indices(li, fi) {
      return pub.getLinkedFrameIndices(li, fi);
    },
    buffers(li, fi) {
      return this.frame(li, fi).pixels;
    }
  };
}

function jsonRoundtrip(p, data) {
  return new Promise((resolve, reject) => {
    p.utils.serialization.Deserializer.deserialize(data, resolve, reject);
  });
}

function arrayBufferRoundtrip(p, buffer) {
  return new Promise((resolve) => {
    p.utils.serialization.arraybuffer.ArrayBufferDeserializer.deserialize(buffer, resolve);
  });
}

/* ------------------------------------------------------------------ */
/* group: edit — painting, shared canvas, cache invalidation           */
/* ------------------------------------------------------------------ */

async function runEdit({load, check}) {
  const e = buildEnv(load, {
    history: false,
    seeds: [
      [[[0, 0, RED]], []],
      [[[0, 0, GREEN]], []]
    ]
  });
  const {pub, raw, M} = e;

  // Linked duplicate inserts one slot after index 0 in every layer.
  pub.duplicateLinkedFrameAt(0);
  check('edit', raw.getFrameCount() === 3, 'linked duplicate inserts one time slot per layer');
  check('edit', raw.currentFrameIndex === 1 && raw.currentLayerIndex === 0,
    'linked duplicate selects the new slot (index 1)');
  check('edit', eqArray(e.indices(0, 0), [0, 1]) && eqArray(e.indices(0, 1), [0, 1]),
    'layer 0 A and A\' report linked indices [0,1]');
  check('edit', eqArray(e.indices(1, 0), [0, 1]) && eqArray(e.indices(1, 1), [0, 1]),
    'layer 1 has its own [0,1] group');
  check('edit', e.buffers(0, 0) === e.buffers(0, 1),
    'linked slots share the exact mutable pixel buffer');
  check('edit', e.buffers(0, 0) !== e.buffers(1, 0),
    'groups of different layers use distinct buffers (same slot index does not cross layers)');
  check('edit', e.frame(0, 0).linkGroup !== e.frame(1, 0).linkGroup,
    'each layer owns its LinkGroup instance');

  // Real SimplePen drawing through member A' (layer 0, slot 1) syncs A.
  e.stroke(e.frame(0, 1), 1, 1, RED);
  check('edit', e.pixel(0, 1, 1, 1) === RED, 'SimplePen stroke lands on the drawn member');
  check('edit', e.pixel(0, 0, 1, 1) === RED, 'SimplePen stroke is immediately visible on linked A');
  check('edit', e.pixel(1, 0, 1, 1) === 0 && e.pixel(1, 1, 1, 1) === 0,
    'drawing in layer 0 does not touch layer 1 group');

  // CachedFrameProcessor must miss for every member after a shared-cel mutation.
  const cache = new M.frame.CachedFrameProcessor();
  let processorCalls = 0;
  cache.setFrameProcessor((frame) => {
    processorCalls++;
    return frame.getPixel(2, 2);
  });
  const memberA = e.frame(0, 0);
  const memberAprime = e.frame(0, 1);
  check('edit', cache.get(memberA) === 0 && cache.get(memberAprime) === 0,
    'cache primes both members at (2,2)');
  check('edit', processorCalls === 2, 'both members processed once on prime');
  memberAprime.setPixel(2, 2, BLUE);
  check('edit', cache.get(memberAprime) === BLUE,
    'CachedFrameProcessor returns fresh result for the mutated member');
  check('edit', cache.get(memberA) === BLUE,
    'CachedFrameProcessor returns fresh result for the other linked member');
  check('edit', processorCalls === 4,
    'each member reprocessed once after the shared version bump');

  // Independent frame cache behavior is unchanged.
  const solo = new M.Frame(2, 2);
  const soloCache = new M.frame.CachedFrameProcessor();
  let soloCalls = 0;
  soloCache.setFrameProcessor((frame) => { soloCalls++; return frame.getPixel(0, 0); });
  soloCache.get(solo);
  solo.setPixel(0, 0, RED);
  soloCache.get(solo);
  check('edit', soloCalls === 2 && soloCache.get(solo) === RED,
    'ordinary independent frame cache still invalidates on setPixel');

  // Frame.clear on one member empties the shared cel for all members.
  memberA.clear();
  check('edit', e.pixel(0, 0, 0, 0) === 0 && e.pixel(0, 1, 1, 1) === 0 && e.pixel(0, 1, 2, 2) === 0,
    'Frame.clear clears every linked member pixels');
  check('edit', e.buffers(0, 0) === e.buffers(0, 1),
    'Frame.clear keeps the shared buffer reference');

  // Frame.setPixels overwrites the shared backing in place.
  const grid = new Uint32Array(e.width * e.height);
  grid[0] = GREEN;                 // (0,0)
  grid[e.width * e.height - 1] = MAGENTA; // (3,3)
  memberAprime.setPixels(grid);
  check('edit', e.pixel(0, 0, 0, 0) === GREEN && e.pixel(0, 0, 3, 3) === MAGENTA,
    'Frame.setPixels on one member updates the other member');
  check('edit', e.pixel(0, 1, 0, 0) === GREEN && e.pixel(0, 1, 3, 3) === MAGENTA,
    'setPixels content is read back from the mutated member too');
  check('edit', e.buffers(0, 0) === e.buffers(0, 1),
    'Frame.setPixels does not replace the shared buffer identity');

  // SimplePen.replay (the history replay primitive) writes the shared cel.
  e.pen.replay(memberAprime, {pixels: [{col: 2, row: 1, color: AMBER}]});
  check('edit', e.pixel(0, 0, 2, 1) === AMBER && e.pixel(0, 1, 2, 1) === AMBER,
    'SimplePen.replay syncs linked members');

  // Unlink the current layer/slot: private copy, isolation thereafter.
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(1);
  check('edit', pub.unlinkCurrentCel() === true, 'unlink on a linked slot reports success');
  check('edit', eqArray(e.indices(0, 1), [1]), 'unlinked slot reports only itself');
  check('edit', eqArray(e.indices(0, 0), [0]), 'remaining group member still reports its own index');
  check('edit', e.buffers(0, 1) !== e.buffers(0, 0), 'unlinked slot gets a private pixel buffer');
  check('edit', e.pixel(0, 1, 0, 0) === GREEN && e.pixel(0, 1, 3, 3) === MAGENTA,
    'unlinked slot keeps a copy of the current cel pixels');

  e.frame(0, 1).setPixel(0, 0, BLUE);
  check('edit', e.pixel(0, 1, 0, 0) === BLUE && e.pixel(0, 0, 0, 0) === GREEN,
    'painting the unlinked slot no longer changes the former group member');

  // Layer 1 group is untouched by the layer-0 unlink.
  check('edit', eqArray(e.indices(1, 0), [0, 1]) && e.buffers(1, 0) === e.buffers(1, 1),
    'other layers keep their linkage after an unlink in layer 0');
  e.frame(1, 0).setPixel(1, 1, RED);
  check('edit', e.pixel(1, 1, 1, 1) === RED && e.pixel(0, 0, 1, 1) === 0,
    'editing the other layer group syncs its members and never crosses layers');

  // Unlink on already-independent slots is a no-op returning false.
  check('edit', pub.unlinkCurrentCel() === false, 'repeated unlink on independent slot is a no-op');
  pub.setCurrentFrameIndex(2);
  check('edit', pub.unlinkCurrentCel() === false, 'unlink on the independent B slot is a no-op');
}

/* ------------------------------------------------------------------ */
/* group: structure — move/delete/layer duplication, group semantics    */
/* ------------------------------------------------------------------ */

async function runStructure({load, check}) {
  // --- identical pixels never auto-merge; per-layer groups -------------
  {
    const e = buildEnv(load, {
      history: false,
      seeds: [
        [[[0, 0, RED]], []],
        [[[0, 0, RED]], []] // identical image in another layer
      ]
    });
    const {pub} = e;
    check('structure', eqArray(e.indices(0, 0), [0]) && eqArray(e.indices(1, 0), [0]),
      'independent slots start as singleton indices');
    pub.duplicateLinkedFrameAt(0);
    check('structure', eqArray(e.indices(0, 0), [0, 1]) && eqArray(e.indices(0, 1), [0, 1]),
      'layer 0 linked group created');
    check('structure', eqArray(e.indices(1, 0), [0, 1]) && eqArray(e.indices(1, 1), [0, 1]),
      'layer 1 linked group created independently');
    check('structure', e.frame(0, 0).linkGroup !== e.frame(1, 0).linkGroup,
      'equal pixels in two layers do not create a cross-layer group');
    check('structure', e.buffers(0, 0) !== e.buffers(1, 0),
      'equal pixels in two layers keep separate buffers');
  }

  // --- normal duplicate is independent and keeps existing links --------
  {
    const e = buildEnv(load, {
      history: false,
      seeds: [
        [[[0, 0, RED]], []],
        [[[0, 0, GREEN]], []]
      ]
    });
    const {pub} = e;
    pub.duplicateLinkedFrameAt(0); // [A, A', B] per layer, group [0,1]
    pub.duplicateFrameAt(0);       // normal copy inserted at 0: [copy, A, A', B]
    check('structure', e.raw.getFrameCount() === 4 && e.raw.getLayerAt(1).size() === 4,
      'normal duplicate keeps time-slot counts aligned across layers');

    const copy = e.frame(0, 0);
    const A = e.frame(0, 1);
    const Aprime = e.frame(0, 2);
    check('structure', copy.pixels !== A.pixels, 'normal duplicate gets an independent pixel buffer');
    check('structure', eqArray(e.indices(0, 1), [1, 2]) && eqArray(e.indices(0, 2), [1, 2]),
      'pre-existing link group follows its slots to new indices after insertion');
    check('structure', eqArray(e.indices(0, 0), [0]), 'normal copy is an independent slot');

    copy.setPixel(3, 3, MAGENTA);
    check('structure', A.getPixel(3, 3) === 0 && Aprime.getPixel(3, 3) === 0,
      'mutating a normal copy does not touch the linked group');
    A.setPixel(2, 2, AMBER);
    check('structure', Aprime.getPixel(2, 2) === AMBER && copy.getPixel(2, 2) === 0,
      'mutating the linked group syncs members but not the independent copy');

    // Duplicate the whole current layer: internal links preserved, no shared
    // pixels with the source layer.
    pub.setCurrentLayerIndex(0);
    pub.duplicateCurrentLayer();
    // Layers now: [Ink(0), Ink (clone)(1), BG(2)].
    check('structure', e.raw.getLayerCount ? e.raw.getLayerCount() === 3 : e.doc.getLayers().length === 3,
      'duplicating a layer adds one layer');
    const cloneLayer = e.raw.getLayerAt(1);
    const sourceLayer = e.raw.getLayerAt(0);
    check('structure', cloneLayer.getName().indexOf('clone') !== -1, 'cloned layer has a clone name');
    check('structure', cloneLayer.getLinkedFrameIndices(1).length === 2 &&
      eqArray(cloneLayer.getLinkedFrameIndices(1), [1, 2]) &&
      eqArray(cloneLayer.getLinkedFrameIndices(2), [1, 2]),
      'cloned layer preserves its internal [1,2] link group');
    check('structure', cloneLayer.getFrameAt(1).pixels === cloneLayer.getFrameAt(2).pixels,
      'cloned group members share the clone\'s own mutable buffer');
    let noSharedWithSource = true;
    for (let i = 0; i < cloneLayer.size(); i++) {
      if (cloneLayer.getFrameAt(i).pixels === sourceLayer.getFrameAt(i).pixels) {
        noSharedWithSource = false;
      }
    }
    check('structure', noSharedWithSource,
      'every cloned cel has independent pixels from the source layer');

    cloneLayer.getFrameAt(1).setPixel(1, 1, BLUE);
    check('structure', cloneLayer.getFrameAt(2).getPixel(1, 1) === BLUE,
      'cloned layer internal linkage still syncs');
    check('structure', sourceLayer.getFrameAt(1).getPixel(1, 1) === 0,
      'editing the clone does not affect the source layer');
    sourceLayer.getFrameAt(1).setPixel(1, 1, GREEN);
    check('structure', sourceLayer.getFrameAt(2).getPixel(1, 1) === GREEN &&
      cloneLayer.getFrameAt(1).getPixel(1, 1) === BLUE,
      'editing the source does not affect the cloned layer');
  }

  // --- move slots and delete members; indices shift but cels stay correct -
  {
    const e = buildEnv(load, {
      history: false,
      layers: 2,
      frames: 3,
      seeds: [
        [ [[0, 0, RED]], [[0, 0, GREEN]], [[0, 0, BLUE]] ],
        [ [[0, 0, RED]], [[0, 0, GREEN]], [[0, 0, BLUE]] ]
      ]
    });
    const {pub} = e;
    // Start [A(red), B(green), C(blue)]. Linked-dup A twice -> [A,A',A'',B,C]
    // with group [0,1,2].
    pub.duplicateLinkedFrameAt(0);
    pub.duplicateLinkedFrameAt(1);
    check('structure', e.raw.getFrameCount() === 5, 'two linked duplicates create five slots');
    check('structure', eqArray(e.indices(0, 0), [0, 1, 2]) &&
      eqArray(e.indices(0, 1), [0, 1, 2]) && eqArray(e.indices(0, 2), [0, 1, 2]),
      'three members share one group');
    check('structure', e.buffers(0, 0) === e.buffers(0, 1) && e.buffers(0, 1) === e.buffers(0, 2),
      'all three members share one buffer');

    // Move B (index 3) to the front: [B, A, A', A'', C].
    pub.moveFrame(3, 0);
    check('structure', e.frame(0, 0).getPixel(0, 0) === GREEN && e.frame(0, 1).getPixel(0, 0) === RED &&
      e.frame(0, 4).getPixel(0, 0) === BLUE,
      'moveFrame only reorders slots (pixel lineage follows the frames)');
    check('structure', eqArray(e.indices(0, 1), [1, 2, 3]) &&
      eqArray(e.indices(0, 2), [1, 2, 3]) && eqArray(e.indices(0, 3), [1, 2, 3]),
      'group indices follow the moved slots to [1,2,3]');
    check('structure', eqArray(e.indices(0, 0), [0]) && eqArray(e.indices(0, 4), [4]),
      'moved B and C remain independent at their new indices');

    // Delete the earliest-created group member: original A now at index 1.
    pub.removeFrameAt(1);
    check('structure', e.raw.getFrameCount() === 4 && e.raw.getLayerAt(1).size() === 4,
      'deleting a slot removes it from every aligned layer');
    // Order now [B, A', A'', C]; survivors at [1,2].
    check('structure', e.frame(0, 1).getPixel(0, 0) === RED && e.frame(0, 2).getPixel(0, 0) === RED,
      'surviving group members keep their cel pixels after earliest-member deletion');
    check('structure', eqArray(e.indices(0, 1), [1, 2]) && eqArray(e.indices(0, 2), [1, 2]),
      'deleting the earliest member does not dissolve the remaining group');
    check('structure', e.buffers(0, 1) === e.buffers(0, 2),
      'surviving members still share the mutable buffer after deletion');
    e.frame(0, 2).setPixel(1, 1, AMBER);
    check('structure', e.frame(0, 1).getPixel(1, 1) === AMBER,
      'editing a survivor syncs the other survivor after index shifts');

    // Same persistence in the second layer, with independent group identity.
    check('structure', eqArray(e.indices(1, 1), [1, 2]) && e.buffers(1, 1) === e.buffers(1, 2),
      'second layer group survives the same move/delete independently');
    check('structure', e.buffers(0, 1) !== e.buffers(1, 1),
      'layer groups never share buffers across layers');

    // Delete one more member (A' at index 1), leaving a singleton, then link
    // duplicate the survivor: the group relationship continues by cel identity.
    pub.removeFrameAt(1);
    check('structure', e.raw.getFrameCount() === 3, 'second deletion keeps aligned counts');
    check('structure', eqArray(e.indices(0, 1), [1]) && e.frame(0, 1).getPixel(1, 1) === AMBER,
      'last survivor retains its cel after the rest of the group was deleted');
    pub.duplicateLinkedFrameAt(1);
    // Order [B, A'', new, C]; new group [1,2].
    check('structure', eqArray(e.indices(0, 1), [1, 2]) && eqArray(e.indices(0, 2), [1, 2]),
      'linked duplicate from a lone survivor rebuilds a group at current indices');
    e.frame(0, 2).setPixel(2, 2, MAGENTA);
    check('structure', e.frame(0, 1).getPixel(2, 2) === MAGENTA,
      'new group members sync after later index shifts and deletions');
  }

  // --- unlink scopes to current layer + current slot --------------------
  {
    const e = buildEnv(load, {history: false});
    const {pub} = e;
    pub.duplicateLinkedFrameAt(0);
    pub.setCurrentLayerIndex(0);
    pub.setCurrentFrameIndex(1);
    pub.unlinkCurrentCel();
    check('structure', eqArray(e.indices(0, 1), [1]) && eqArray(e.indices(1, 0), [0, 1]),
      'unlink affects only the current layer/slot; the other layer group stays linked');
    e.frame(1, 0).setPixel(3, 3, CYAN);
    check('structure', e.frame(1, 1).getPixel(3, 3) === CYAN && e.frame(0, 1).getPixel(3, 3) === 0,
      'post-unlink edits stay inside the remaining layer group');
  }
}

/* ------------------------------------------------------------------ */
/* group: roundtrip — JSON + ArrayBuffer formats and legacy files      */
/* ------------------------------------------------------------------ */

async function runRoundtrip({load, check}) {
  const e = buildEnv(load, {
    history: false,
    layers: 2,
    frames: 2,
    seeds: [
      [[[0, 0, RED]], [[1, 1, GREEN]]],
      [[[0, 0, RED]], [[0, 0, BLUE]]]
    ]
  });
  const {p, pub, doc} = e;
  const S = p.utils.serialization;

  // The public controller inserts slots in EVERY aligned layer: starting from
  // [A, B] in each layer, two linked duplicates produce [A,A',A'',B] with a
  // [0,1,2] group in both layers. Then only layer 0's newest member (index 2)
  // is unlinked, leaving layer 0 with an intact [0,1] group plus a private
  // slot at 2 and independent B at 3; layer 1 keeps its intact [0,1,2] group
  // and independent B at 3.
  pub.duplicateLinkedFrameAt(0);
  pub.duplicateLinkedFrameAt(1);
  pub.setCurrentLayerIndex(0);
  pub.setCurrentFrameIndex(2);
  check('roundtrip', pub.unlinkCurrentCel() === true, 'setup: unlink newest member in layer 0');
  e.frame(0, 1).setPixel(2, 2, MAGENTA);   // layer0 group [0,1] paint
  e.frame(0, 2).setPixel(3, 3, BLUE);      // detached layer0 A'' private paint
  e.frame(0, 0).setPixel(1, 1, AMBER);     // layer0 group [0,1] paint

  // Layer 1 keeps its intact [0,1,2] group with a shared marker.
  e.frame(1, 0).setPixel(1, 1, AMBER);

  // Third layer: two independent frames with identical pixels (must stay independent).
  const sameA = new p.model.Frame(e.width, e.height);
  const sameB = new p.model.Frame(e.width, e.height);
  sameA.setPixel(0, 0, RED);
  sameB.setPixel(0, 0, RED);
  const sameLayer = new p.model.Layer('IdenticalIndependent');
  sameLayer.addFrame(sameA);
  sameLayer.addFrame(sameB);
  doc.addLayer(sameLayer);

  // ---- JSON .piskel roundtrip ----
  const json = S.Serializer.serialize(doc);
  check('roundtrip', typeof json === 'string' && json.indexOf('linkedCels') !== -1,
    'JSON serializer emits linkedCels metadata');
  const parsed = JSON.parse(json);
  check('roundtrip', parsed.modelVersion === 2 && Array.isArray(parsed.piskel.layers),
    'JSON envelope keeps model version and layer strings');

  const decJson = await jsonRoundtrip(p, parsed);
  await e.tick();
  check('roundtrip', decJson.getLayers().length === 3, 'JSON roundtrip restores all layers');
  check('roundtrip', decJson.getLayerAt(0).size() === 4 && decJson.getLayerAt(1).size() === 4 &&
    decJson.getLayerAt(2).size() === 2, 'JSON roundtrip restores per-layer slot counts');

  const jl0 = decJson.getLayerAt(0);
  const jl1 = decJson.getLayerAt(1);
  const jl2 = decJson.getLayerAt(2);
  check('roundtrip', eqArray(jl0.getLinkedFrameIndices(0), [0, 1]) &&
    eqArray(jl0.getLinkedFrameIndices(1), [0, 1]), 'JSON restores layer0 group [0,1]');
  check('roundtrip', eqArray(jl0.getLinkedFrameIndices(2), [2]) &&
    eqArray(jl0.getLinkedFrameIndices(3), [3]), 'JSON restores unlinked/independent slots');
  check('roundtrip', jl0.getFrameAt(0).pixels === jl0.getFrameAt(1).pixels,
    'JSON restored group shares one mutable buffer');
  check('roundtrip', jl0.getFrameAt(0).getPixel(2, 2) === MAGENTA &&
    jl0.getFrameAt(1).getPixel(2, 2) === MAGENTA &&
    jl0.getFrameAt(0).getPixel(1, 1) === AMBER, 'JSON group pixels survive PNG roundtrip');
  check('roundtrip', jl0.getFrameAt(2).getPixel(3, 3) === BLUE &&
    jl0.getFrameAt(2).getPixel(2, 2) === 0 &&
    jl0.getFrameAt(0).getPixel(3, 3) === 0, 'JSON unlinked slot keeps only its private pixels');
  check('roundtrip', eqArray(jl1.getLinkedFrameIndices(0), [0, 1, 2]) &&
    eqArray(jl1.getLinkedFrameIndices(2), [0, 1, 2]) &&
    jl1.getFrameAt(0).pixels === jl1.getFrameAt(1).pixels &&
    jl1.getFrameAt(1).pixels === jl1.getFrameAt(2).pixels &&
    jl1.getFrameAt(0).getPixel(1, 1) === AMBER &&
    jl1.getFrameAt(2).getPixel(0, 0) === RED &&
    eqArray(jl1.getLinkedFrameIndices(3), [3]) &&
    jl1.getFrameAt(3).getPixel(0, 0) === BLUE, 'JSON restores layer1 [0,1,2] group, pixels and independent B');
  check('roundtrip', eqArray(jl2.getLinkedFrameIndices(0), [0]) &&
    eqArray(jl2.getLinkedFrameIndices(1), [1]) &&
    jl2.getFrameAt(0).pixels !== jl2.getFrameAt(1).pixels,
    'two pixel-identical independent frames stay independent after JSON roundtrip');
  jl2.getFrameAt(0).setPixel(2, 2, CYAN);
  check('roundtrip', jl2.getFrameAt(1).getPixel(2, 2) === 0,
    'identical independent images do not share mutation after load');
  check('roundtrip', jl0.getFrameAt(0).pixels !== jl1.getFrameAt(0).pixels,
    'JSON groups of different layers get distinct buffers');
  check('roundtrip', jl0.getFrameAt(0).pixels !== doc.getLayerAt(0).getFrameAt(0).pixels,
    'loaded cel does not share a buffer with the pre-load document');

  // Two separate loads of the same file never share cels.
  const decJson2 = await jsonRoundtrip(p, JSON.parse(json));
  await e.tick();
  check('roundtrip', decJson2.getLayerAt(0).getFrameAt(0).pixels !==
    decJson.getLayerAt(0).getFrameAt(0).pixels, 'two JSON loads create independent cel buffers');

  // ---- ArrayBuffer roundtrip ----
  const packed = S.arraybuffer.ArrayBufferSerializer.serialize(doc);
  check('roundtrip', packed instanceof ArrayBuffer && packed.byteLength > 0,
    'ArrayBuffer serializer returns a non-empty buffer');
  const magicOffset = Buffer.from(packed).indexOf(Buffer.from('LNKC'));
  check('roundtrip', magicOffset >= 0, 'ArrayBuffer contains the LNKC link trailer marker');

  const decAb = await arrayBufferRoundtrip(p, packed);
  await e.tick();
  const al0 = decAb.getLayerAt(0);
  const al1 = decAb.getLayerAt(1);
  const al2 = decAb.getLayerAt(2);
  check('roundtrip', eqArray(al0.getLinkedFrameIndices(0), [0, 1]) &&
    eqArray(al0.getLinkedFrameIndices(1), [0, 1]) &&
    al0.getFrameAt(0).pixels === al0.getFrameAt(1).pixels,
    'ArrayBuffer restores layer0 group with shared buffer');
  check('roundtrip', eqArray(al0.getLinkedFrameIndices(2), [2]) &&
    al0.getFrameAt(2).getPixel(3, 3) === BLUE,
    'ArrayBuffer restores the unlinked private slot');
  check('roundtrip', al0.getFrameAt(0).getPixel(2, 2) === MAGENTA &&
    al0.getFrameAt(1).getPixel(1, 1) === AMBER, 'ArrayBuffer group pixels survive');
  check('roundtrip', eqArray(al1.getLinkedFrameIndices(0), [0, 1, 2]) &&
    eqArray(al1.getLinkedFrameIndices(2), [0, 1, 2]) &&
    al1.getFrameAt(0).pixels === al1.getFrameAt(1).pixels &&
    al1.getFrameAt(1).pixels === al1.getFrameAt(2).pixels &&
    al1.getFrameAt(2).getPixel(1, 1) === AMBER &&
    eqArray(al1.getLinkedFrameIndices(3), [3]), 'ArrayBuffer restores layer1 [0,1,2] group');
  check('roundtrip', eqArray(al2.getLinkedFrameIndices(0), [0]) &&
    eqArray(al2.getLinkedFrameIndices(1), [1]) &&
    al2.getFrameAt(0).pixels !== al2.getFrameAt(1).pixels,
    'ArrayBuffer keeps identical independent frames separate');
  const decAb2 = await arrayBufferRoundtrip(p, packed);
  await e.tick();
  check('roundtrip', decAb2.getLayerAt(1).getFrameAt(0).pixels !==
    decAb.getLayerAt(1).getFrameAt(0).pixels, 'two ArrayBuffer loads create independent cels');

  // ---- Legacy JSON: strip linkedCels exactly like an old file ---------
  const legacyLayers = parsed.piskel.layers.map((layerString) => {
    const layerData = JSON.parse(layerString);
    delete layerData.linkedCels;
    return JSON.stringify(layerData);
  });
  const legacyJsonData = {
    modelVersion: parsed.modelVersion,
    piskel: Object.assign({}, parsed.piskel, {layers: legacyLayers})
  };
  const decLegacyJson = await jsonRoundtrip(p, legacyJsonData);
  await e.tick();
  let legacyJsonAllIndependent = true;
  decLegacyJson.getLayers().forEach((layer) => {
    for (let i = 0; i < layer.size(); i++) {
      if (layer.getLinkedFrameIndices(i).length !== 1) {
        legacyJsonAllIndependent = false;
      }
      for (let j = i + 1; j < layer.size(); j++) {
        if (layer.getFrameAt(i).pixels === layer.getFrameAt(j).pixels) {
          legacyJsonAllIndependent = false;
        }
      }
    }
  });
  check('roundtrip', legacyJsonAllIndependent,
    'old JSON without linkedCels loads every slot independent (no buffer sharing)');
  check('roundtrip', decLegacyJson.getLayerAt(0).getFrameAt(0).getPixel(2, 2) === MAGENTA &&
    decLegacyJson.getLayerAt(0).getFrameAt(2).getPixel(3, 3) === BLUE,
    'legacy JSON still decodes PNG pixel content correctly');

  // ---- Legacy ArrayBuffer: truncate the trailer (original layout) -----
  const legacyBuffer = packed.slice(0, magicOffset);
  check('roundtrip', legacyBuffer.byteLength < packed.byteLength,
    'legacy buffer is the trailer-free prefix');
  const decLegacyAb = await arrayBufferRoundtrip(p, legacyBuffer);
  await e.tick();
  let legacyAbAllIndependent = true;
  decLegacyAb.getLayers().forEach((layer) => {
    for (let i = 0; i < layer.size(); i++) {
      if (layer.getLinkedFrameIndices(i).length !== 1) {
        legacyAbAllIndependent = false;
      }
    }
  });
  check('roundtrip', legacyAbAllIndependent,
    'old ArrayBuffer without LNKC trailer loads every slot independent');
  check('roundtrip', decLegacyAb.getLayerAt(0).getFrameAt(0).getPixel(2, 2) === MAGENTA &&
    decLegacyAb.getLayerAt(1).getFrameAt(0).getPixel(1, 1) === AMBER,
    'legacy ArrayBuffer still restores PNG pixels correctly');
}

/* ------------------------------------------------------------------ */
/* group: history — replay + auto snapshots + selection restore          */
/* ------------------------------------------------------------------ */

async function runHistory({load, check}) {
  // ===== Scenario H1: normal REPLAY undo/redo around link ops ==========
  {
    const e = buildEnv(load, {
      layers: 2,
      frames: 2,
      seeds: [
        [[[0, 0, RED]], []],
        [[[0, 0, GREEN]], []]
      ]
    });
    const {pub, raw, h, p} = e;

    check('history', h.stateQueue.length === 1 && !!h.stateQueue[0].piskel,
      'HistoryService init records one SNAPSHOT state');

    pub.duplicateLinkedFrameAt(0);
    check('history', h.stateQueue.length === 2, 'linked duplicate is exactly one undo record');
    check('history', h.stateQueue[1].action.type === p.service.HistoryService.REPLAY &&
      h.stateQueue[1].action.scope === pub &&
      h.stateQueue[1].action.replay.fn === raw.duplicateLinkedFrameAt,
      'linked duplicate state replays the raw linked-duplicate command');

    // Red stroke on layer 0 / slot 1 via the real pen release path.
    pub.setCurrentLayerIndex(0);
    pub.setCurrentFrameIndex(1);
    e.stroke(e.frame(0, 1), 1, 1, RED);
    check('history', h.stateQueue.length === 3, 'stroke adds its original pen record');
    check('history', h.stateQueue[2].action.scope instanceof p.tools.drawing.SimplePen,
      'stroke history keeps the SimplePen scope/replay');
    check('history', e.pixel(0, 0, 1, 1) === RED, 'red stroke synced through the shared cel');

    // Valid unlink = one record.
    check('history', pub.unlinkCurrentCel() === true, 'valid unlink performs the split');
    check('history', h.stateQueue.length === 4, 'valid unlink is exactly one undo record');
    check('history', h.stateQueue[3].action.scope === pub &&
      Array.isArray(h.stateQueue[3].action.replay.args) &&
      h.stateQueue[3].action.state.frameIndex === 1 &&
      h.stateQueue[3].action.state.layerIndex === 0,
      'unlink record replays against the recorded pre-unlink selection');

    // Blue stroke on the now-independent slot.
    e.stroke(e.frame(0, 1), 2, 2, BLUE);
    check('history', h.stateQueue.length === 5, 'post-unlink stroke records normally');

    // Independent unlinks add nothing.
    const queueLength = h.stateQueue.length;
    check('history', pub.unlinkCurrentCel() === false, 'unlink on independent slot is rejected');
    pub.setCurrentFrameIndex(2);
    check('history', pub.unlinkCurrentCel() === false, 'unlink on the B slot is rejected');
    check('history', h.stateQueue.length === queueLength,
      'independent-slot unlink creates no history record');

    // Undo once -> state 3 (post-unlink, blue stroke undone).
    h.lastLoadState = -1;
    h.undo();
    await e.tick();
    check('history', h.currentIndex === 3, 'undo #1 reaches state 3 (unlink)');
    let l0 = raw.getLayerAt(0);
    check('history', !l0.getFrameAt(1).linkGroup && !!l0.getFrameAt(0).linkGroup,
      'undo restores the split: A\' independent, A still in its group');
    check('history', l0.getFrameAt(0).pixels !== l0.getFrameAt(1).pixels,
      'undo restores distinct cel buffers');
    check('history', l0.getFrameAt(1).getPixel(1, 1) === RED &&
      l0.getFrameAt(1).getPixel(2, 2) === 0,
      'undo keeps the red pixels copied at unlink time and removes the later blue');
    check('history', raw.currentLayerIndex === 0 && raw.currentFrameIndex === 1,
      'undo restores the selected frame/layer');

    // Undo again -> state 2 (red stroke, group fully linked).
    h.lastLoadState = -1;
    h.undo();
    await e.tick();
    check('history', h.currentIndex === 2, 'undo #2 reaches state 2 (linked red stroke)');
    l0 = raw.getLayerAt(0);
    check('history', eqArray(pub.getLinkedFrameIndices(0, 0), [0, 1]) &&
      eqArray(pub.getLinkedFrameIndices(0, 1), [0, 1]),
      'undo restores the linked group membership');
    check('history', l0.getFrameAt(0).pixels === l0.getFrameAt(1).pixels,
      'undo restores the shared mutable cel (not two look-alike disconnected images)');
    check('history', l0.getFrameAt(0).getPixel(1, 1) === RED &&
      l0.getFrameAt(1).getPixel(1, 1) === RED,
      'undo restores shared stroke pixels on both members');
    check('history', raw.currentFrameIndex === 1, 'undo restores selection on A\'');

    // Redo -> state 3 (unlink).
    h.lastLoadState = -1;
    h.redo();
    await e.tick();
    check('history', h.currentIndex === 3, 'redo reaches state 3');
    l0 = raw.getLayerAt(0);
    check('history', !l0.getFrameAt(1).linkGroup && !!l0.getFrameAt(0).linkGroup &&
      l0.getFrameAt(0).pixels !== l0.getFrameAt(1).pixels &&
      l0.getFrameAt(1).getPixel(1, 1) === RED,
      'redo restores the unlinked structure and its copied pixels');

    // Redo -> state 4 (blue stroke).
    h.lastLoadState = -1;
    h.redo();
    await e.tick();
    check('history', h.currentIndex === 4, 'redo reaches state 4');
    l0 = raw.getLayerAt(0);
    check('history', l0.getFrameAt(1).getPixel(2, 2) === BLUE &&
      l0.getFrameAt(0).getPixel(2, 2) === 0 &&
      l0.getFrameAt(0).getPixel(1, 1) === RED,
      'redo replays the blue stroke on the independent cel only');
    check('history', raw.currentFrameIndex === 1, 'redo restores final selection');

    // Full undo to the initial snapshot.
    for (let i = 0; i < 4; i++) {
      h.lastLoadState = -1;
      h.undo();
      await e.tick();
    }
    check('history', h.currentIndex === 0, 'four undos reach the initial snapshot state');
    check('history', raw.getFrameCount() === 2, 'initial snapshot restores two slots per layer');
    check('history', eqArray(pub.getLinkedFrameIndices(0, 0), [0]),
      'initial document has no linked groups');
    check('history', raw.currentLayerIndex === 0 && raw.currentFrameIndex === 0,
      'full undo restores the initial frame/layer selection');
    check('history', e.pixel(0, 0, 0, 0) === RED && e.pixel(1, 0, 0, 0) === GREEN,
      'initial seed pixels restored for both layers');

    // Full redo back to the latest state.
    for (let i = 0; i < 4; i++) {
      h.lastLoadState = -1;
      h.redo();
      await e.tick();
    }
    check('history', h.currentIndex === 4, 'four redos reach the latest state');
    l0 = raw.getLayerAt(0);
    check('history', !l0.getFrameAt(1).linkGroup && !!l0.getFrameAt(0).linkGroup &&
      l0.getFrameAt(1).getPixel(2, 2) === BLUE && l0.getFrameAt(0).getPixel(1, 1) === RED,
      'full redo restores pixels + groups together');
    check('history', raw.currentLayerIndex === 0 && raw.currentFrameIndex === 1,
      'full redo restores the selected frame/layer');

    // Linear history branch: undo to state 2, then a new command truncates the future.
    h.lastLoadState = -1; h.undo(); await e.tick(); // 4 -> 3
    h.lastLoadState = -1; h.undo(); await e.tick(); // 3 -> 2
    pub.setLayerOpacityAt(0, 0.5);
    check('history', h.stateQueue.length === 4 && h.currentIndex === 3,
      'new command after undo truncates the linear future and appends one state');
    check('history', Math.abs(raw.getLayerAt(0).getOpacity() - 0.5) < 1e-6,
      'branch command is applied to the restored document');
  }

  // ===== Scenario H2: cross the automatic snapshot at state 50 =========
  {
    const e = buildEnv(load, {
      layers: 2,
      frames: 2,
      seeds: [
        [[[0, 0, RED]], []],
        [[[0, 0, GREEN]], []]
      ]
    });
    const {pub, raw, h, p} = e;

    pub.duplicateLinkedFrameAt(0); // state 1
    pub.setCurrentLayerIndex(0);
    pub.setCurrentFrameIndex(1);
    e.stroke(e.frame(0, 1), 1, 1, RED); // state 2
    pub.unlinkCurrentCel();            // state 3
    e.stroke(e.frame(0, 1), 2, 2, BLUE); // state 4

    // Pad with replayable no-op states until saveState's auto-snapshot fires
    // at currentIndex % SNAPSHOT_PERIOD === 0 (state index 50).
    const noopScope = { replay() {} };
    while (h.stateQueue.length < 51) {
      h.saveState({type: p.service.HistoryService.REPLAY, scope: noopScope, replay: {}});
    }
    check('history', h.currentIndex === 50, 'padding reaches state index 50');
    check('history', !!h.stateQueue[50].piskel, 'state 50 carries an automatic serialized snapshot');
    check('history', Buffer.from(h.stateQueue[50].piskel).indexOf(Buffer.from('LNKC')) >= 0,
      'automatic snapshot bytes include the linked-cel trailer');

    // A real stroke after the auto snapshot, on the still-linked layer 1 pair.
    pub.setCurrentLayerIndex(1);
    pub.setCurrentFrameIndex(1);
    e.stroke(e.frame(1, 1), 1, 1, GREEN); // state 51
    check('history', h.stateQueue.length === 52 && h.currentIndex === 51,
      'post-snapshot stroke is state 51');

    // Undo to state 50: HistoryService loads the AUTO snapshot and restores
    // linkage through the ArrayBuffer trailer (no command replay needed here).
    h.lastLoadState = -1;
    h.undo();
    await e.tick();
    check('history', h.currentIndex === 50, 'undo to the auto-snapshot state');
    let l1 = raw.getLayerAt(1);
    check('history', eqArray(pub.getLinkedFrameIndices(1, 0), [0, 1]) &&
      eqArray(pub.getLinkedFrameIndices(1, 1), [0, 1]) &&
      l1.getFrameAt(0).pixels === l1.getFrameAt(1).pixels,
      'auto snapshot restores the layer-1 linked group as a shared cel');
    const l0 = raw.getLayerAt(0);
    check('history', !l0.getFrameAt(1).linkGroup && l0.getFrameAt(1).getPixel(2, 2) === BLUE,
      'auto snapshot also preserves the earlier unlink + blue pixels');
    check('history', raw.currentLayerIndex === 1 && raw.currentFrameIndex === 1,
      'selection after loading the auto snapshot matches the next state record');

    // Redo state 51: the green stroke replays on the restored shared group.
    h.lastLoadState = -1;
    h.redo();
    await e.tick();
    check('history', h.currentIndex === 51, 'redo replays the post-snapshot stroke state');
    l1 = raw.getLayerAt(1);
    check('history', l1.getFrameAt(0).getPixel(1, 1) === GREEN &&
      l1.getFrameAt(1).getPixel(1, 1) === GREEN,
      'stroke replay across the auto snapshot syncs both linked members');

    // Undo twice more: 51 -> 50 (snapshot) -> 49 (initial snapshot + replay
    // of every real and padding state in between).
    h.lastLoadState = -1; h.undo(); await e.tick(); // -> 50
    h.lastLoadState = -1; h.undo(); await e.tick(); // -> 49
    check('history', h.currentIndex === 49, 'long replay undo reaches state 49');
    check('history', raw.getLayerAt(0).getFrameAt(1).getPixel(2, 2) === BLUE,
      'long replay reproduces the blue stroke through all intervening states');
    check('history', eqArray(pub.getLinkedFrameIndices(1, 0), [0, 1]) &&
      raw.getLayerAt(1).getFrameAt(0).getPixel(1, 1) === 0,
      'long replay stops before the post-snapshot green stroke');

    // Redo back to 51 via the auto snapshot + single stroke replay.
    h.lastLoadState = -1; h.redo(); await e.tick(); // -> 50
    h.lastLoadState = -1; h.redo(); await e.tick(); // -> 51
    check('history', h.currentIndex === 51 &&
      raw.getLayerAt(1).getFrameAt(1).getPixel(1, 1) === GREEN,
      'redo across the auto-snapshot boundary restores the final stroke');
  }
}

/**
 * Driver entry point: runs every required group against one shared load factory.
 * The driver supplies check(group, condition, message) (see task_support/run.cjs).
 */
async function run({load, check}) {
  await runEdit({load, check});
  await runStructure({load, check});
  await runRoundtrip({load, check});
  await runHistory({load, check});
}

module.exports = {run};

/* Direct execution: node test/linked-cels.cjs */
if (require.main === module) {
  const {load} = require('../task_support/platform.cjs');
  let checks = 0;
  run({
    load,
    check(group, condition, message) {
      if (typeof condition !== 'boolean') {
        throw new Error('check condition must be boolean: ' + group + ' / ' + message);
      }
      if (!condition) {
        console.error('FAIL [' + group + '] ' + message);
        process.exitCode = 1;
        throw new Error('assertion failed: ' + message);
      }
      checks++;
      console.log('  ok [' + group + '] ' + message);
    }
  }).then(() => {
    if (!process.exitCode) {
      console.log('LINKED_CELS_TEST_OK checks=' + checks);
    }
  }).catch((err) => {
    console.error(err);
    process.exit(1);
  });
}
