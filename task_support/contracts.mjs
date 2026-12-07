// Regression contract for the coordinated batch layout entry added to
// Floating UI. Run with:
//   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
//
// The core cases drive the REAL @floating-ui/core computePosition pipeline
// through a deterministic platform. The DOM cases drive the REAL
// packages/dom entry + platform inside jsdom (the isolated environment under
// task_support/.domenv), with layout rectangles simulated at the platform
// boundary so ancestor scaling and scrolling flow through the production
// coordinate conversion code.
import {createRequire} from 'node:module';

import {
  computeBatchPosition,
  batchComputePosition,
  computeBatchPositions,
  batchIntersectionArea,
  computePosition as coreComputePosition,
  offset as coreOffset,
} from '@floating-ui/core';
import {
  computeBatchPosition as domComputeBatchPosition,
  applyBatchLayout,
  computePosition as domComputePosition,
  platform as domPlatform,
  offset as domOffset,
} from '../packages/dom/src/index.ts';

const requireDomEnv = createRequire(new URL('./.domenv/package.json', import.meta.url));
const {JSDOM} = requireDomEnv('jsdom');

const EPS = 1e-6;
const CLIP = {x: 0, y: 0, width: 500, height: 200};

// ---------------------------------------------------------------------------
// Deterministic in-memory platform: same Platform contract as the real one,
// geometry is authored directly in the batch coordinate space.
// ---------------------------------------------------------------------------
function fakePlatform(refs, floats, counts) {
  return {
    async getElementRects({reference, floating}) {
      if (counts) {
        counts[reference.id] = (counts[reference.id] ?? 0) + 1;
      }
      const referenceRect = refs[reference.id];
      const size = floats[floating.id];
      return {
        reference: referenceRect,
        floating: {x: 0, y: 0, width: size.w, height: size.h},
      };
    },
    async isRTL() {
      return false;
    },
  };
}

function makeItem(id, overrides = {}) {
  return {
    id,
    reference: {id},
    floating: {id},
    priority: 0,
    placements: ['bottom'],
    ...overrides,
  };
}

function chosenSignature(result, ids) {
  return ids.map((id) => {
    const r = result.byId[id];
    return [
      r.status,
      r.placement,
      r.requestedPlacement,
      r.listIndex,
      r.x,
      r.y,
      r.feasible,
      r.clippingOverflowArea,
      r.protectionConflicts.map((c) => `${c.withId}:${c.area}`).join(','),
    ];
  });
}

// ---------------------------------------------------------------------------
// Real DOM (jsdom) harness with a simulated layout model. The platform code
// under test is the production packages/dom platform; only layout-only
// outputs (getBoundingClientRect / offset sizes / offsetParent) are stubbed,
// exactly the inputs a real browser supplies.
// ---------------------------------------------------------------------------
function setupDomWorld({scale = 1, scrollTop = 0} = {}) {
  const html = `<!doctype html><html><head><meta charset="utf-8"></head>
<body style="margin:0;padding:0;">
<div id="scaler" style="transform-origin:0 0;transform:scale(${scale});">
  <div id="panel" style="position:relative;width:600px;height:400px;overflow:hidden;">
    <button id="r1" type="button" style="position:absolute;left:40px;top:40px;width:60px;height:24px;"></button>
    <button id="r2" type="button" style="position:absolute;left:420px;top:40px;width:60px;height:24px;"></button>
    <button id="r3" type="button" style="position:absolute;left:40px;top:200px;width:60px;height:24px;"></button>
    <div id="f1" style="position:absolute;width:100px;height:28px;"></div>
    <div id="f2" style="position:absolute;width:100px;height:28px;"></div>
    <div id="f3" style="position:absolute;width:120px;height:32px;"></div>
  </div>
</div></body></html>`;

  const dom = new JSDOM(html, {pretendToBeVisual: true});
  const {window} = dom;
  globalThis.window = window;
  globalThis.document = window.document;
  for (const key of [
    'Node', 'Element', 'HTMLElement', 'SVGElement', 'Document', 'DocumentFragment',
    'Text', 'Comment', 'ShadowRoot', 'Window', 'CSSStyleDeclaration', 'DOMRect',
    'DOMRectList', 'getComputedStyle', 'requestAnimationFrame',
    'cancelAnimationFrame', 'MutationObserver', 'CustomEvent', 'Event', 'MouseEvent',
  ]) {
    if (window[key] !== undefined) {
      globalThis[key] = window[key];
    }
  }
  globalThis.getComputedStyle = window.getComputedStyle.bind(window);

  const document = window.document;
  const panel = document.getElementById('panel');
  const r1 = document.getElementById('r1');
  const r2 = document.getElementById('r2');
  const r3 = document.getElementById('r3');
  const f1 = document.getElementById('f1');
  const f2 = document.getElementById('f2');
  const f3 = document.getElementById('f3');

  // Logical (unscaled, unscrolled) viewport rectangles. Panel origin is
  // (200,100); anchors sit at panel-relative (40,40), (420,40), (40,200).
  const logicalRects = new Map([
    [panel, {left: 200, top: 100, width: 600, height: 400, offW: 600, offH: 400}],
    [r1, {left: 240, top: 140, width: 60, height: 24, offW: 60, offH: 24}],
    [r2, {left: 620, top: 140, width: 60, height: 24, offW: 60, offH: 24}],
    [r3, {left: 240, top: 300, width: 60, height: 24, offW: 60, offH: 24}],
    [f1, {left: 0, top: 0, width: 100, height: 28, offW: 100, offH: 28}],
    [f2, {left: 0, top: 0, width: 100, height: 28, offW: 100, offH: 28}],
    [f3, {left: 0, top: 0, width: 120, height: 32, offW: 120, offH: 32}],
  ]);

  let scroll = scrollTop;
  Object.defineProperty(panel, 'scrollTop', {
    configurable: true,
    get: () => scroll,
    set: (value) => {
      scroll = value;
    },
  });
  Object.defineProperty(panel, 'scrollLeft', {configurable: true, get: () => 0});

  const bcrCalls = new Map();
  for (const [el, logical] of logicalRects) {
    const counter = {n: 0};
    bcrCalls.set(el, counter);
    const isPanel = el === panel;
    el.getBoundingClientRect = function getBoundingClientRect() {
      counter.n++;
      let {left, top, width, height} = logical;
      if (scroll !== 0 && !isPanel) {
        top -= scroll;
      }
      if (scale !== 1) {
        left *= scale;
        top *= scale;
        width *= scale;
        height *= scale;
      }
      return {
        x: left,
        y: top,
        left,
        top,
        width,
        height,
        right: left + width,
        bottom: top + height,
        toJSON() {},
      };
    };
    Object.defineProperty(el, 'offsetWidth', {
      configurable: true,
      get: () => logical.offW,
    });
    Object.defineProperty(el, 'offsetHeight', {
      configurable: true,
      get: () => logical.offH,
    });
    Object.defineProperty(el, 'clientLeft', {configurable: true, get: () => 0});
    Object.defineProperty(el, 'clientTop', {configurable: true, get: () => 0});
  }
  for (const floating of [f1, f2, f3]) {
    Object.defineProperty(floating, 'offsetParent', {
      configurable: true,
      get: () => panel,
    });
  }

  const items = [
    {id: 'note-a', reference: r1, floating: f1, priority: 3, placements: ['bottom', 'top', 'right']},
    {id: 'note-c', reference: r3, floating: f3, priority: 2, placements: ['top', 'bottom', 'left']},
    {id: 'note-b', reference: r2, floating: f2, priority: 1, placements: ['bottom', 'top']},
  ];
  const clipRect = {x: 0, y: 0, width: 600, height: 400};

  return {window, document, panel, r1, r2, r3, f1, f2, f3, items, clipRect, bcrCalls};
}

// ---------------------------------------------------------------------------
// Contract entry point.
// ---------------------------------------------------------------------------
export default async function contracts({assert, check}) {
  // ===== 1. API surface and the single-item API remain intact ===============
  check(typeof computeBatchPosition === 'function', 'core exports computeBatchPosition');
  check(typeof domComputeBatchPosition === 'function', 'dom exports computeBatchPosition');
  assert.equal(batchComputePosition, computeBatchPosition, 'batchComputePosition is an alias');
  assert.equal(computeBatchPositions, computeBatchPosition, 'computeBatchPositions is an alias');
  assert.equal(typeof applyBatchLayout, 'function', 'dom exports applyBatchLayout');
  assert.equal(typeof batchIntersectionArea, 'function', 'geometry helper is exported');

  // The original single-item core API is unchanged and still computes the
  // baseline placement exactly.
  const coreSingle = await coreComputePosition(
    {},
    {},
    {
      placement: 'bottom',
      platform: {
        getElementRects: async () => ({
          reference: {x: 10, y: 20, width: 40, height: 10},
          floating: {x: 0, y: 0, width: 20, height: 8},
        }),
        isRTL: async () => false,
      },
    },
  );
  assert.equal(coreSingle.x, 20, 'single-item core x unchanged');
  assert.equal(coreSingle.y, 30, 'single-item core y unchanged');
  assert.equal(coreSingle.placement, 'bottom', 'single-item core placement unchanged');

  // The batch accepts either (items, config) or a single config object.
  const overloadPlatform = fakePlatform(
    {a: {x: 10, y: 20, width: 40, height: 10}},
    {a: {w: 20, h: 8}},
  );
  const overloadResult = await computeBatchPosition({
    items: [makeItem('a', {placements: ['bottom']})],
    platform: overloadPlatform,
    clippingRect: {x: 0, y: 0, width: 300, height: 200},
  });
  assert.equal(overloadResult.byId.a.x, 20, 'single-config overload works');
  assert.equal(overloadResult.byId.a.y, 30, 'single-config overload y');

  // Empty batch is a well-formed no-op.
  const empty = await computeBatchPosition([], {
    platform: fakePlatform({}, {}),
    clippingRect: CLIP,
  });
  assert.deepEqual(empty.items, [], 'empty batch has no items');
  assert.equal(empty.feasible, true, 'empty batch is feasible');
  assert.deepEqual(empty.order, [], 'empty batch order');

  // Validation errors are rejections, not hangs.
  await assert.rejects(
    computeBatchPosition([makeItem('a')], {clippingRect: CLIP}),
    /platform/,
    'missing platform rejects',
  );
  await assert.rejects(
    computeBatchPosition([makeItem('a')], {platform: fakePlatform({}, {}), clippingRect: null}),
    /clippingRect/,
    'missing clippingRect rejects',
  );
  await assert.rejects(
    computeBatchPosition([makeItem('a'), makeItem('a')], {
      platform: fakePlatform({a: {x: 0, y: 0, width: 1, height: 1}}, {a: {w: 1, h: 1}}),
      clippingRect: CLIP,
    }),
    /duplicate item id/,
    'duplicate ids reject',
  );
  await assert.rejects(
    computeBatchPosition([makeItem('a', {placements: []})], {
      platform: fakePlatform({a: {x: 0, y: 0, width: 1, height: 1}}, {a: {w: 1, h: 1}}),
      clippingRect: CLIP,
    }),
    /placements/,
    'empty placements reject',
  );

  // ===== 2. Priority + id ordering, input-order stability ==================
  const orderRefs = {
    a: {x: 20, y: 20, width: 40, height: 20},
    b: {x: 200, y: 20, width: 40, height: 20},
    c: {x: 60, y: 120, width: 40, height: 20},
  };
  const orderFloats = {a: {w: 60, h: 20}, b: {w: 60, h: 20}, c: {w: 60, h: 20}};

  const priorityRun = await computeBatchPosition(
    [
      makeItem('c', {priority: 5, placements: ['bottom']}),
      makeItem('a', {priority: 1, placements: ['bottom']}),
      makeItem('b', {priority: 5, placements: ['bottom']}),
    ],
    {platform: fakePlatform(orderRefs, orderFloats), clippingRect: {x: 0, y: 0, width: 300, height: 220}},
  );
  assert.deepEqual(priorityRun.order, ['b', 'c', 'a'], 'priority desc then id asc');
  assert.deepEqual(
    priorityRun.layout.map((l) => l.id),
    ['b', 'c', 'a'],
    'layout follows selection order',
  );
  // `items` keeps caller input order while `order` is the sorted order.
  assert.deepEqual(priorityRun.items.map((i) => i.id), ['c', 'a', 'b'], 'items preserve input order');

  // Same priority sorts by id even when input is reverse alphabetical.
  const equalPriority = await computeBatchPosition(
    [makeItem('z'), makeItem('a'), makeItem('m')],
    {platform: fakePlatform({z: orderRefs.a, a: orderRefs.b, m: orderRefs.c}, {z: orderFloats.a, a: orderFloats.b, m: orderFloats.c}), clippingRect: {x: 0, y: 0, width: 300, height: 220}},
  );
  assert.deepEqual(equalPriority.order, ['a', 'm', 'z'], 'equal priority breaks by id');

  // The overlap/distance geometry used by the next sections.
  const overlapRefs = {
    x: {x: 80, y: 100, width: 30, height: 10},
    y: {x: 220, y: 100, width: 30, height: 10},
  };
  const overlapFloats = {x: {w: 60, h: 16}, y: {w: 60, h: 16}};
  const overlapItems = [
    makeItem('x', {priority: 0, placements: ['right', 'left']}),
    makeItem('y', {priority: 0, placements: ['left', 'right']}),
  ];

  // Every input permutation must yield the identical complete layout result.
  const permutations = [
    [overlapItems[0], overlapItems[1]],
    [overlapItems[1], overlapItems[0]],
  ];
  const signatures = [];
  const layoutSignatures = [];
  for (const [index, list] of permutations.entries()) {
    const run = await computeBatchPosition(list, {
      platform: fakePlatform(overlapRefs, overlapFloats),
      clippingRect: CLIP,
    });
    signatures.push(chosenSignature(run, ['x', 'y']));
    layoutSignatures.push(run.layout.map((l) => [l.id, l.requestedPlacement, l.listIndex, l.x, l.y]));
    assert.equal(run.search, 'exhaustive', `permutation ${index} uses exhaustive search`);
    assert.equal(run.evaluatedAssignments, 4, `permutation ${index} evaluates 2x2 assignments`);
  }
  assert.deepEqual(signatures[0], signatures[1], 'byId layout stable across input order');
  assert.deepEqual(layoutSignatures[0], layoutSignatures[1], 'priority-ordered layout stable across input order');

  // ===== 3. Minimize floating overlap (rule 2) ============================
  const overlapRun = await computeBatchPosition(overlapItems, {
    platform: fakePlatform(overlapRefs, overlapFloats),
    clippingRect: CLIP,
  });
  // The list-first combination x=right {110,97,60,16} + y=left {160,97,60,16}
  // overlaps by 10*16 = 160 px^2. The optimizer instead keeps x at its
  // list-first `right` (zero overlap with y's alternative `right` at 250) and
  // moves y to its list-second `right` (250,97).
  const xRight = overlapRun.byId.x.candidates.find((c) => c.requestedPlacement === 'right');
  const yLeft = overlapRun.byId.y.candidates.find((c) => c.requestedPlacement === 'left');
  assert.equal(batchIntersectionArea(xRight.rect, yLeft.rect), 160, 'list-first pair indeed overlaps 160px²');
  assert.deepEqual(
    overlapRun.layout.map((l) => [l.id, l.requestedPlacement, l.listIndex, l.x, l.y]),
    [
      ['x', 'right', 0, 110, 97],
      ['y', 'right', 1, 250, 97],
    ],
    'overlap minimization overrides y list order',
  );
  assert.equal(overlapRun.totalOverlapArea, 0, 'winning layout has zero overlap');
  assert.deepEqual(overlapRun.overlaps, [], 'no overlap pairs reported');
  assert.equal(overlapRun.feasible, true, 'all chosen candidates hard-feasible');

  // ===== 4. Squared distance to previous round (rule 3) ===================
  const distanceRun = await computeBatchPosition(
    [
      makeItem('x', {placements: ['right', 'left'], previous: {x: 20, y: 97}}),
      makeItem('y', {placements: ['left', 'right']}),
    ],
    {platform: fakePlatform(overlapRefs, overlapFloats), clippingRect: CLIP},
  );
  // Staying at x's previous position (x=left candidate at (20,97)) beats the
  // list-preferred x=right (distance² 8100), while overlap stays zero.
  assert.deepEqual(
    distanceRun.layout.map((l) => [l.id, l.requestedPlacement, l.listIndex, l.x, l.y]),
    [
      ['x', 'left', 1, 20, 97],
      ['y', 'left', 0, 160, 97],
    ],
    'previous-distance criterion precedes allowed-list order',
  );
  assert.equal(distanceRun.totalDistanceSquared, 0, 'winner sits on previous positions');
  assert.equal(distanceRun.byId.x.distanceSquared, 0, 'x distance squared is zero');

  // No previous positions => distance key is neutral and list order decides.
  assert.equal(overlapRun.totalDistanceSquared, null, 'no previous => null total distance');

  // ===== 5. Allowed-list order is the final tie-break (rule 4) =============
  const singleList = await computeBatchPosition(
    [makeItem('solo', {placements: ['top', 'bottom', 'left', 'right']})],
    {
      platform: fakePlatform({solo: {x: 50, y: 50, width: 20, height: 10}}, {solo: {w: 30, h: 12}}),
      clippingRect: {x: 0, y: 0, width: 400, height: 300},
    },
  );
  assert.equal(singleList.byId.solo.requestedPlacement, 'top', 'first allowed placement wins with no other criteria');
  assert.equal(singleList.byId.solo.listIndex, 0);
  // top coords: x centered = 50+10-15 = 45; y = 50-12 = 38.
  assert.equal(singleList.byId.solo.x, 45, 'list tiebreak keeps computed x');
  assert.equal(singleList.byId.solo.y, 38, 'list tiebreak keeps computed y');

  // ===== 6. No feasible candidate: explainable overflow + conflicts ========
  // 6a. Protection-zone conflict against another anchor.
  const guardRefs = {
    guard: {x: 100, y: 100, width: 80, height: 40},
    intruder: {x: 120, y: 120, width: 20, height: 10},
  };
  const guardFloats = {guard: {w: 40, h: 20}, intruder: {w: 50, h: 20}};
  const protectionRun = await computeBatchPosition(
    [
      makeItem('intruder', {priority: 0, placements: ['bottom']}),
      makeItem('guard', {priority: 10, placements: ['bottom']}),
    ],
    {platform: fakePlatform(guardRefs, guardFloats), clippingRect: {x: 0, y: 0, width: 400, height: 300}},
  );
  assert.deepEqual(protectionRun.order, ['guard', 'intruder'], 'high priority guard first');
  assert.equal(protectionRun.byId.guard.status, 'placed', 'high-priority guard stays feasible');
  assert.equal(protectionRun.byId.guard.x, 120, 'guard x');
  assert.equal(protectionRun.byId.guard.y, 140, 'guard y');
  assert.equal(protectionRun.byId.intruder.status, 'protection-conflict', 'intruder flagged');
  assert.equal(protectionRun.feasible, false, 'batch infeasible when a chosen candidate violates protection');
  assert.equal(protectionRun.protectionConflicts.length, 1, 'one protection conflict reported');
  const pc = protectionRun.protectionConflicts[0];
  assert.equal(pc.kind, 'protection');
  assert.equal(pc.itemId, 'intruder');
  assert.equal(pc.withId, 'guard', 'conflict names the protected anchor');
  assert.ok(Math.abs(pc.area - 500) < EPS, `protection area 500 got ${pc.area}`);
  assert.ok(
    protectionRun.conflicts.some((c) => c.kind === 'protection' && c.itemId === 'intruder' && c.withId === 'guard'),
    'unified conflicts list contains protection entry',
  );
  // The unavoidable float-vs-float overlap is reported separately.
  assert.equal(protectionRun.overlaps.length, 1, 'float overlap pair reported');
  assert.ok(Math.abs(protectionRun.overlaps[0].area - 350) < EPS, 'float overlap area 350');

  // 6b. Pure clipping overflow: best-effort choice plus side report.
  const lostRun = await computeBatchPosition(
    [makeItem('lost', {placements: ['bottom', 'top', 'left', 'right']})],
    {
      platform: fakePlatform(
        {lost: {x: 500, y: 500, width: 40, height: 20}},
        {lost: {w: 60, h: 20}},
      ),
      clippingRect: {x: 0, y: 0, width: 100, height: 100},
    },
  );
  assert.equal(lostRun.feasible, false, 'lost batch not feasible');
  assert.equal(lostRun.byId.lost.status, 'overflow', 'lost item status overflow');
  assert.equal(lostRun.overflow.length, 1, 'one overflow report');
  const report = lostRun.overflow[0];
  assert.equal(report.id, 'lost');
  assert.ok(report.overflowArea > 0, 'overflow area positive');
  assert.ok(Object.values(report.overflow).some((v) => v > 0), 'at least one overflow side positive');
  assert.ok(lostRun.byId.lost.candidates.every((c) => c.insideClipping === false), 'no candidate inside clip');
  // Best-effort winner is the candidate with the smallest violation key.
  const minArea = Math.min(...lostRun.byId.lost.candidates.map((c) => c.clippingOverflowArea));
  assert.equal(lostRun.byId.lost.clippingOverflowArea, minArea, 'best-effort picks least overflow');

  // 6c. protectionPadding expands anchor protection zones.
  const paddingRun = await computeBatchPosition(
    [
      makeItem('a', {placements: ['bottom']}),
      makeItem('b', {placements: ['bottom']}),
    ],
    {
      platform: fakePlatform(
        {a: {x: 0, y: 0, width: 20, height: 10}, b: {x: 30, y: 0, width: 20, height: 10}},
        {a: {w: 40, h: 10}, b: {w: 40, h: 10}},
      ),
      clippingRect: {x: -50, y: -50, width: 300, height: 200},
      protectionPadding: 6,
    },
  );
  // a-bottom rect {x:-10,y:10,40x10} -> x[-10,30]; b protection expanded by 6 is
  // {x:24,y:-6,32x22} -> x[24,56], y[-6,16]; intersection x[24,30]=6 * y[10,16]=6 = 36.
  assert.equal(paddingRun.byId.a.status, 'protection-conflict', 'padded protection triggers conflict');
  assert.ok(
    paddingRun.protectionConflicts.some((c) => c.withId === 'b' && Math.abs(c.area - 36) < EPS),
    'padded protection area is 36',
  );

  // ===== 7. Middleware reset bounded; failures isolated per item ===========
  let resetInvocations = 0;
  const resetLoopMiddleware = {
    name: 'reset-loop-contract',
    fn: async (state) => {
      resetInvocations++;
      // Unbounded-feeling reset: computePosition caps resets at MAX_RESET_COUNT.
      return {x: state.x, y: state.y, reset: true};
    },
  };
  const resetCounts = {};
  const resetStart = Date.now();
  let resetWatchdog;
  const resetWatchdogPromise = new Promise((_, reject) => {
    resetWatchdog = setTimeout(() => reject(new Error('reset loop hung the batch')), 5000);
  });
  let resetRun;
  try {
    resetRun = await Promise.race([
      computeBatchPosition(
        [makeItem('loop', {placements: ['bottom']}), makeItem('ok', {placements: ['bottom']})],
        {
          platform: fakePlatform(
            {loop: {x: 10, y: 10, width: 20, height: 10}, ok: {x: 100, y: 10, width: 20, height: 10}},
            {loop: {w: 30, h: 12}, ok: {w: 30, h: 12}},
            resetCounts,
          ),
          clippingRect: CLIP,
          middleware: [resetLoopMiddleware],
        },
      ),
      resetWatchdogPromise,
    ]);
  } finally {
    clearTimeout(resetWatchdog);
  }
  assert.ok(Date.now() - resetStart < 5000, 'reset-loop batch terminates promptly');
  assert.equal(resetRun.byId.loop.status, 'placed', 'reset-loop item still resolves');
  assert.equal(resetRun.byId.ok.status, 'placed', 'sibling item resolves');
  assert.equal(resetRun.byId.loop.x, 5, 'reset-capped coords for loop x');
  assert.equal(resetRun.byId.loop.y, 20, 'reset-capped coords for loop y');
  assert.ok(resetInvocations > 50, `reset middleware actually ran repeated passes (${resetInvocations})`);
  assert.ok(resetInvocations <= 2 * 60, `reset passes bounded per candidate (${resetInvocations})`);
  assert.deepEqual(resetCounts, {loop: 1, ok: 1}, 'underlying rect read once per item despite resets');

  // A reset that asks for fresh rects is served from the per-item snapshot.
  const rectResetMiddleware = {
    name: 'reset-rects-contract',
    fn: async () => ({reset: {rects: true}}),
  };
  const rectResetCounts = {};
  const rectResetRun = await computeBatchPosition(
    [makeItem('r', {placements: ['bottom']})],
    {
      platform: fakePlatform({r: {x: 10, y: 10, width: 20, height: 10}}, {r: {w: 30, h: 12}}, rectResetCounts),
      clippingRect: CLIP,
      middleware: [rectResetMiddleware],
    },
  );
  assert.equal(rectResetRun.byId.r.status, 'placed', 'rects-reset loop bounded and placed');
  assert.deepEqual(rectResetCounts, {r: 1}, 'reset rect re-reads hit the snapshot, not the platform');

  // Throwing middleware on one item must not kill the batch or other items.
  const boomMiddleware = {
    name: 'boom-contract',
    fn: async () => {
      throw new Error('middleware boom-contract');
    },
  };
  const failureRun = await computeBatchPosition(
    [
      makeItem('boom', {placements: ['bottom', 'top'], middleware: [boomMiddleware]}),
      makeItem('healthy', {placements: ['bottom']}),
    ],
    {
      platform: fakePlatform(
        {boom: {x: 10, y: 10, width: 20, height: 10}, healthy: {x: 100, y: 10, width: 20, height: 10}},
        {boom: {w: 30, h: 12}, healthy: {w: 30, h: 12}},
      ),
      clippingRect: CLIP,
    },
  );
  assert.equal(failureRun.byId.boom.status, 'error', 'throwing item marked error');
  assert.equal(failureRun.byId.boom.candidateFailures.length, 2, 'both placements recorded failures');
  assert.match(failureRun.byId.boom.candidateFailures[0].error, /boom-contract/, 'failure keeps message');
  assert.equal(failureRun.byId.healthy.status, 'placed', 'healthy sibling still placed');
  assert.equal(failureRun.byId.healthy.x, 95, 'healthy sibling coords correct');
  assert.ok(
    failureRun.conflicts.some((c) => c.kind === 'error' && c.itemId === 'boom'),
    'error conflict entry explainable',
  );
  assert.equal(failureRun.feasible, false, 'batch not feasible when an item errors');

  // A platform rect failure for one item is isolated too.
  const sickPlatform = {
    async getElementRects({reference}) {
      if (reference.id === 'sick') {
        throw new Error('rect measurement sick');
      }
      return {reference: {x: 100, y: 10, width: 20, height: 10}, floating: {x: 0, y: 0, width: 30, height: 12}};
    },
    async isRTL() {
      return false;
    },
  };
  const sickRun = await computeBatchPosition(
    [makeItem('sick', {placements: ['bottom']}), makeItem('well', {placements: ['bottom']})],
    {platform: sickPlatform, clippingRect: CLIP},
  );
  assert.equal(sickRun.byId.sick.status, 'error', 'rect failure item error');
  assert.match(sickRun.byId.sick.error ?? '', /rect measurement sick/, 'rect error message preserved');
  assert.equal(sickRun.byId.well.status, 'placed', 'other item survives platform failure');

  // ===== 8. Candidates really go through computePosition + middleware =======
  const mwRun = await computeBatchPosition(
    [makeItem('mw', {placements: ['bottom']})],
    {
      platform: fakePlatform({mw: {x: 20, y: 20, width: 40, height: 20}}, {mw: {w: 60, h: 20}}),
      clippingRect: {x: 0, y: 0, width: 300, height: 200},
      middleware: [coreOffset(8)],
    },
  );
  // Base bottom is (10,40); offset(8) pushes along the main (y) axis.
  assert.equal(mwRun.byId.mw.x, 10, 'middleware x applied');
  assert.equal(mwRun.byId.mw.y, 48, 'middleware offset applied via computePosition');
  assert.equal(mwRun.byId.mw.middlewareData.offset?.placement, 'bottom', 'middlewareData retained');

  const directMw = await coreComputePosition(
    {id: 'mw'},
    {id: 'mw'},
    {
      placement: 'bottom',
      middleware: [coreOffset(8)],
      platform: fakePlatform({mw: {x: 20, y: 20, width: 40, height: 20}}, {mw: {w: 60, h: 20}}),
    },
  );
  assert.deepEqual(
    {x: mwRun.byId.mw.x, y: mwRun.byId.mw.y, data: mwRun.byId.mw.middlewareData},
    {x: directMw.x, y: directMw.y, data: directMw.middlewareData},
    'batch candidate matches the standalone computePosition+middleware result',
  );

  // ===== 9. One rect read per item per update (platform level) =============
  const readCounts = {};
  const readRun = await computeBatchPosition(
    [
      makeItem('r1', {placements: ['bottom', 'top', 'right', 'left']}),
      makeItem('r2', {placements: ['bottom', 'top', 'right', 'left']}),
      makeItem('r3', {placements: ['bottom', 'top', 'right', 'left']}),
    ],
    {
      platform: fakePlatform(
        {
          r1: {x: 10, y: 10, width: 20, height: 10},
          r2: {x: 120, y: 10, width: 20, height: 10},
          r3: {x: 230, y: 10, width: 20, height: 10},
        },
        {r1: {w: 40, h: 12}, r2: {w: 40, h: 12}, r3: {w: 40, h: 12}},
        readCounts,
      ),
      clippingRect: {x: 0, y: 0, width: 400, height: 200},
    },
  );
  assert.deepEqual(readCounts, {r1: 1, r2: 1, r3: 1}, 'getElementRects once per item despite 4 placements each');
  assert.equal(readRun.layout.length, 3, 'three assignments produced');

  // ===== 10. Real DOM platform entry: scaling, scrolling, order, apply =====
  await runDomContracts({assert, check, setupDomWorld, domComputeBatchPosition, applyBatchLayout, domComputePosition, domPlatform, domOffset, chosenSignature});

  console.log('CONTRACTS_SECTIONS_OK');
}

async function runDomContracts(deps) {
  const {
    assert, check, setupDomWorld,
    domComputeBatchPosition, applyBatchLayout, domComputePosition, domPlatform, domOffset,
    chosenSignature,
  } = deps;

  const ids = ['note-a', 'note-b', 'note-c'];
  const expectedBaseline = [
    ['placed', 'bottom', 'bottom', 0, 20, 64, true, 0, ''],
    ['placed', 'bottom', 'bottom', 0, 400, 64, true, 0, ''],
    ['placed', 'top', 'top', 0, 10, 168, true, 0, ''],
  ];
  // chosenSignature orders by the ids array passed in; use priority-independent
  // id order note-a,note-b,note-c so the expectation table is explicit.

  // ---- 10a. Baseline real DOM platform + compute/apply phase separation --
  const world = setupDomWorld({scale: 1, scrollTop: 0});
  const baseline = await domComputeBatchPosition(world.items, {
    clippingRect: world.clipRect,
    platform: domPlatform,
  });
  assert.equal(baseline.feasible, true, 'DOM baseline all feasible');
  assert.deepEqual(chosenSignature(baseline, ids), expectedBaseline, 'DOM baseline complete layout');
  assert.deepEqual(baseline.order, ['note-a', 'note-c', 'note-b'], 'DOM selection order by priority');
  assert.deepEqual(
    baseline.layout.map((l) => [l.id, l.x, l.y]),
    [
      ['note-a', 20, 64],
      ['note-c', 10, 168],
      ['note-b', 400, 64],
    ],
    'DOM priority-ordered layout coordinates',
  );

  // Computation must not write styles; application is a separate phase.
  assert.equal(world.f1.style.left, '', 'no left write during compute');
  assert.equal(world.f1.style.top, '', 'no top write during compute');
  const written = applyBatchLayout(world.items, baseline);
  assert.equal(written.length, 3, 'apply writes three positions');
  assert.equal(world.f1.style.position, 'absolute', 'f1 position written');
  assert.equal(world.f1.style.left, '20px', 'f1 left applied');
  assert.equal(world.f1.style.top, '64px', 'f1 top applied');
  assert.equal(world.f2.style.left, '400px', 'f2 left applied');
  assert.equal(world.f2.style.top, '64px', 'f2 top applied');
  assert.equal(world.f3.style.left, '10px', 'f3 left applied');
  assert.equal(world.f3.style.top, '168px', 'f3 top applied');
  check(world.f1.style.left === '20px' && world.f3.style.top === '168px', 'uniform DOM style writes match layout');

  // The original single-item DOM API is unchanged and agrees with the batch
  // candidate generated through the same platform.
  const singleA = await domComputePosition(world.r1, world.f1, {
    placement: 'bottom',
    platform: domPlatform,
  });
  assert.equal(singleA.x, 20, 'single-item DOM computePosition x unchanged');
  assert.equal(singleA.y, 64, 'single-item DOM computePosition y unchanged');
  const batchABottom = baseline.byId['note-a'].candidates.find((c) => c.requestedPlacement === 'bottom');
  assert.equal(batchABottom.x, singleA.x, 'batch candidate x matches single DOM API');
  assert.equal(batchABottom.y, singleA.y, 'batch candidate y matches single DOM API');

  // ---- 10b. Input order permutations stay stable on the DOM platform -----
  const permutations = [
    [world.items[0], world.items[2], world.items[1]], // a,c,b
    [world.items[1], world.items[0], world.items[2]], // b,a,c
    [world.items[2], world.items[1], world.items[0]], // c,b,a
  ];
  const domSignatures = [];
  for (const [index, list] of permutations.entries()) {
    const run = await domComputeBatchPosition(list, {clippingRect: world.clipRect, platform: domPlatform});
    domSignatures.push(chosenSignature(run, ids));
    assert.deepEqual(run.order, ['note-a', 'note-c', 'note-b'], `DOM order stable for permutation ${index}`);
  }
  assert.deepEqual(domSignatures[0], expectedBaseline, 'DOM permutation 1 matches baseline');
  assert.deepEqual(domSignatures[1], expectedBaseline, 'DOM permutation 2 matches baseline');
  assert.deepEqual(domSignatures[2], expectedBaseline, 'DOM permutation 3 matches baseline');

  // Equal priorities on the DOM side sort by id and still pick list-first.
  const equalDomItems = world.items.map((it) => ({...it, priority: 0}));
  const equalDom = await domComputeBatchPosition(equalDomItems, {
    clippingRect: world.clipRect,
    platform: domPlatform,
  });
  assert.deepEqual(equalDom.order, ['note-a', 'note-b', 'note-c'], 'DOM equal priority id order');
  assert.deepEqual(chosenSignature(equalDom, ids), [
    ['placed', 'bottom', 'bottom', 0, 20, 64, true, 0, ''],
    ['placed', 'bottom', 'bottom', 0, 400, 64, true, 0, ''],
    ['placed', 'top', 'top', 0, 10, 168, true, 0, ''],
  ], 'DOM equal priority layout');

  // ---- 10c. Ancestor scaling flows through the real platform scale math --
  const scaled = setupDomWorld({scale: 1.5, scrollTop: 0});
  const scaledRun = await domComputeBatchPosition(scaled.items, {
    clippingRect: scaled.clipRect,
    platform: domPlatform,
  });
  assert.deepEqual(chosenSignature(scaledRun, ids), expectedBaseline, 'ancestor scale 1.5 yields stable CSS-space layout');
  const scaledSingle = await domComputePosition(scaled.r1, scaled.f1, {
    placement: 'bottom',
    platform: domPlatform,
  });
  assert.equal(scaledSingle.x, 20, 'scaled single-item DOM x corrected by getScale');
  assert.equal(scaledSingle.y, 64, 'scaled single-item DOM y corrected by getScale');
  applyBatchLayout(scaled.items, scaledRun);
  assert.equal(scaled.f1.style.left, '20px', 'scaled layout writes unscaled CSS left');
  assert.ok(scaled.bcrCalls.get(scaled.panel).n > 0, 'scale path read panel rects');

  // ---- 10d. Scrolling is compensated by the platform scroll conversion --
  const scrolled = setupDomWorld({scale: 1, scrollTop: 60});
  assert.equal(scrolled.panel.scrollTop, 60, 'scroll fixture armed');
  const scrolledRun = await domComputeBatchPosition(scrolled.items, {
    clippingRect: scrolled.clipRect,
    platform: domPlatform,
  });
  assert.deepEqual(chosenSignature(scrolledRun, ids), expectedBaseline, 'after scrollTop=60 layout stays stable');
  const scrolledSingle = await domComputePosition(scrolled.r1, scrolled.f1, {
    placement: 'bottom',
    platform: domPlatform,
  });
  assert.equal(scrolledSingle.x, 20, 'scrolled single-item DOM x unchanged');
  assert.equal(scrolledSingle.y, 64, 'scrolled single-item DOM y compensates scroll');
  applyBatchLayout(scrolled.items, scrolledRun);
  assert.ok(scrolled.bcrCalls.get(scrolled.r1).n >= 1, 'scrolled r1 rect was measured through the platform');
  assert.equal(scrolled.f3.style.top, '168px', 'scrolled layout writes stable top');

  // ---- 10e. One platform rect read per item inside the DOM entry --------
  const readWorld = setupDomWorld({scale: 1, scrollTop: 0});
  const domReadCounts = {getElementRects: 0};
  const countingPlatform = {
    ...domPlatform,
    getElementRects: async (args) => {
      domReadCounts.getElementRects++;
      return domPlatform.getElementRects.call(domPlatform, args);
    },
  };
  const readDomItems = readWorld.items.map((it) => ({
    ...it,
    placements: ['bottom', 'top', 'right', 'left'],
  }));
  const readDomRun = await domComputeBatchPosition(readDomItems, {
    clippingRect: readWorld.clipRect,
    platform: countingPlatform,
  });
  assert.equal(domReadCounts.getElementRects, 3, 'DOM batch calls getElementRects once per item');
  assert.equal(readWorld.bcrCalls.get(readWorld.r1).n, 1, 'r1 getBoundingClientRect read once');
  assert.equal(readWorld.bcrCalls.get(readWorld.r2).n, 1, 'r2 getBoundingClientRect read once');
  assert.equal(readWorld.bcrCalls.get(readWorld.r3).n, 1, 'r3 getBoundingClientRect read once');
  assert.equal(readDomRun.layout.length, 3, 'DOM read-once batch produced layout');

  // ---- 10f. Real DOM middleware participates in batch candidates --------
  const mwWorld = setupDomWorld({scale: 1, scrollTop: 0});
  const mwRun = await domComputeBatchPosition(
    [{id: 'dom-mw', reference: mwWorld.r1, floating: mwWorld.f1, priority: 0, placements: ['bottom']}],
    {clippingRect: mwWorld.clipRect, platform: domPlatform, middleware: [domOffset(8)]},
  );
  assert.equal(mwRun.byId['dom-mw'].x, 20, 'DOM middleware x');
  assert.equal(mwRun.byId['dom-mw'].y, 72, 'DOM middleware offset y (64+8)');
  assert.equal(mwRun.byId['dom-mw'].middlewareData.offset?.placement, 'bottom', 'DOM middleware data');
  const mwSingle = await domComputePosition(mwWorld.r1, mwWorld.f1, {
    placement: 'bottom',
    middleware: [domOffset(8)],
    platform: domPlatform,
  });
  assert.equal(mwSingle.y, 72, 'standalone DOM middleware agrees');

  check(baseline.feasible && scaledRun.feasible && scrolledRun.feasible, 'DOM batches feasible across order/scale/scroll');
}
