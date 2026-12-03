// Regression contracts for the batch layout entry points.
// Run: node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
import {
  computeBatchPosition,
  computePosition,
  flip,
  offset,
} from '../packages/core/src/index.ts';
import {
  computeBatchPosition as computeBatchPositionDOM,
  computePosition as computePositionDOM,
  offset as offsetDOM,
} from '../packages/dom/src/index.ts';

const CLIPPING = {x: 0, y: 0, width: 400, height: 400};

// --- Shared scenario -------------------------------------------------------
// alpha/beta share priority 10 (id tie-break), delta/gamma share priority 1.
// beta's first-listed placement covers alpha's anchor, gamma's first-listed
// placement overlaps alpha's floating element, delta uses offset() middleware
// and a previous position to pick between two otherwise equal candidates.
function createScenario({scrollY = 0} = {}) {
  const references = {
    alpha: {el: 'ref-alpha'},
    beta: {el: 'ref-beta'},
    delta: {el: 'ref-delta'},
    gamma: {el: 'ref-gamma'},
  };
  const floatings = {
    alpha: {el: 'float-alpha', style: {}},
    beta: {el: 'float-beta', style: {}},
    delta: {el: 'float-delta', style: {}},
    gamma: {el: 'float-gamma', style: {}},
  };
  const referenceRects = new Map([
    [references.alpha, {x: 50, y: 50 + scrollY, width: 20, height: 10}],
    [references.beta, {x: 50, y: 35 + scrollY, width: 20, height: 10}],
    [references.delta, {x: 200, y: 100 + scrollY, width: 20, height: 10}],
    [references.gamma, {x: 50, y: 75 + scrollY, width: 20, height: 10}],
  ]);
  const floatingDims = new Map([
    [floatings.alpha, {width: 20, height: 10}],
    [floatings.beta, {width: 20, height: 10}],
    [floatings.delta, {width: 20, height: 10}],
    [floatings.gamma, {width: 20, height: 10}],
  ]);
  const items = [
    {
      id: 'alpha',
      reference: references.alpha,
      floating: floatings.alpha,
      priority: 10,
      placements: ['bottom', 'top'],
    },
    {
      id: 'beta',
      reference: references.beta,
      floating: floatings.beta,
      priority: 10,
      placements: ['bottom', 'top'],
    },
    {
      id: 'delta',
      reference: references.delta,
      floating: floatings.delta,
      priority: 1,
      placements: ['top', 'bottom'],
      middleware: [offset(2)],
    },
    {
      id: 'gamma',
      reference: references.gamma,
      floating: floatings.gamma,
      priority: 1,
      placements: ['top', 'bottom'],
    },
  ];
  const clippingRect = {...CLIPPING, y: CLIPPING.y + scrollY};
  return {references, floatings, referenceRects, floatingDims, items, clippingRect};
}

function createCounters() {
  return {getElementRects: new Map(), getDimensions: new Map()};
}

function createCorePlatform({referenceRects, floatingDims, clippingRect, counters}) {
  const bump = (table, key) => {
    if (!counters) return;
    const map = counters[table];
    map.set(key, (map.get(key) ?? 0) + 1);
  };
  return {
    // Mirrors the real DOM platform: element rects are derived through
    // `getDimensions`, so both reads are counted independently.
    async getElementRects({reference, floating}) {
      bump('getElementRects', reference);
      const dimensions = await this.getDimensions(floating);
      return {
        reference: {...referenceRects.get(reference)},
        floating: {x: 0, y: 0, ...dimensions},
      };
    },
    getClippingRect: async () => ({...clippingRect}),
    async getDimensions(floating) {
      bump('getDimensions', floating);
      return {...floatingDims.get(floating)};
    },
    isRTL: async () => false,
  };
}

// Full platform override for the DOM entry point, so no real DOM is touched.
function createDOMPlatform({referenceRects, floatingDims, clippingRect, counters, scale = 1}) {
  const offsetParent = {el: 'offset-parent'};
  const core = createCorePlatform({referenceRects, floatingDims, clippingRect, counters});
  const scaleRect = (rect) => ({
    x: rect.x * scale,
    y: rect.y * scale,
    width: rect.width * scale,
    height: rect.height * scale,
  });
  return {
    ...core,
    getClippingRect: async () => scaleRect(clippingRect),
    convertOffsetParentRelativeRectToViewportRelativeRect: async ({rect}) =>
      scaleRect(rect),
    getOffsetParent: async () => offsetParent,
    getScale: async (element) =>
      element === offsetParent ? {x: scale, y: scale} : {x: 1, y: 1},
    isElement: async () => true,
    getDocumentElement: async () => ({}),
    getClientRects: async () => [],
  };
}

// Expected layout of the shared scenario (with previous position for delta).
const EXPECTED_BASE = {
  order: ['alpha', 'beta', 'delta', 'gamma'],
  results: {
    alpha: {
      id: 'alpha',
      x: 50,
      y: 60,
      placement: 'bottom',
      strategy: 'absolute',
      middlewareData: {},
      feasible: true,
      overflow: {top: -60, right: -330, bottom: -330, left: -50},
      conflicts: [],
    },
    beta: {
      id: 'beta',
      x: 50,
      y: 25,
      placement: 'top',
      strategy: 'absolute',
      middlewareData: {},
      feasible: true,
      overflow: {top: -25, right: -330, bottom: -365, left: -50},
      conflicts: [],
    },
    delta: {
      id: 'delta',
      x: 200,
      y: 112,
      placement: 'bottom',
      strategy: 'absolute',
      middlewareData: {offset: {x: 0, y: 2, placement: 'bottom'}},
      feasible: true,
      overflow: {top: -112, right: -180, bottom: -278, left: -200},
      conflicts: [],
    },
    gamma: {
      id: 'gamma',
      x: 50,
      y: 85,
      placement: 'bottom',
      strategy: 'absolute',
      middlewareData: {},
      feasible: true,
      overflow: {top: -85, right: -330, bottom: -305, left: -50},
      conflicts: [],
    },
  },
};

export default async ({assert, check}) => {
  // --- 1. Core batch: priority/id order, protected rects, overlap, previous.
  {
    const scenario = createScenario();
    const platform = createCorePlatform({...scenario, counters: createCounters()});
    const result = await computeBatchPosition(scenario.items, {
      platform,
      clippingRect: scenario.clippingRect,
      previous: new Map([['delta', {x: 200, y: 112}]]),
    });
    assert.deepEqual(result, EXPECTED_BASE);
    // delta's middleware ran through the real middleware pipeline.
    assert.equal(result.results.delta.middlewareData.offset.y, 2);
  }

  // --- 2. Batch result is stable under different input orders.
  {
    const orders = [
      [3, 2, 1, 0],
      [2, 0, 3, 1],
      [1, 3, 0, 2],
    ];
    for (const orderIndexes of orders) {
      const scenario = createScenario();
      const platform = createCorePlatform({...scenario, counters: createCounters()});
      const shuffled = orderIndexes.map((index) => scenario.items[index]);
      const result = await computeBatchPosition(shuffled, {
        platform,
        clippingRect: scenario.clippingRect,
        previous: new Map([['delta', {x: 200, y: 112}]]),
      });
      assert.deepEqual(result, EXPECTED_BASE);
    }
  }

  // --- 3. Same-priority items fall back to allowed-list order without a
  // previous position, and to the nearest previous position with one.
  {
    const scenario = createScenario();
    const platform = createCorePlatform({...scenario, counters: createCounters()});
    const result = await computeBatchPosition(scenario.items, {
      platform,
      clippingRect: scenario.clippingRect,
    });
    assert.deepEqual(result.results.delta, {
      id: 'delta',
      x: 200,
      y: 88,
      placement: 'top',
      strategy: 'absolute',
      middlewareData: {offset: {x: 0, y: -2, placement: 'top'}},
      feasible: true,
      overflow: {top: -88, right: -180, bottom: -302, left: -200},
      conflicts: [],
    });
    // The rest of the batch is unaffected by the missing previous entry.
    assert.equal(result.results.alpha.y, EXPECTED_BASE.results.alpha.y);
    assert.deepEqual(result.order, EXPECTED_BASE.order);
  }

  // --- 4. Infeasible items keep explainable overflow and conflicts.
  {
    const references = {high: {el: 'r-high'}, stuck: {el: 'r-stuck'}, tall: {el: 'r-tall'}};
    const floatings = {high: {style: {}}, stuck: {style: {}}, tall: {style: {}}};
    const referenceRects = new Map([
      [references.high, {x: 50, y: 50, width: 20, height: 10}],
      [references.stuck, {x: 50, y: 35, width: 20, height: 10}],
      [references.tall, {x: 300, y: 380, width: 20, height: 10}],
    ]);
    const floatingDims = new Map([
      [floatings.high, {width: 20, height: 10}],
      [floatings.stuck, {width: 20, height: 10}],
      [floatings.tall, {width: 20, height: 50}],
    ]);
    const platform = createCorePlatform({
      referenceRects,
      floatingDims,
      clippingRect: CLIPPING,
      counters: createCounters(),
    });
    const items = [
      {id: 'tall', reference: references.tall, floating: floatings.tall, priority: 1, placements: ['bottom']},
      {id: 'high', reference: references.high, floating: floatings.high, priority: 10, placements: ['bottom']},
      {id: 'stuck', reference: references.stuck, floating: floatings.stuck, priority: 1, placements: ['bottom']},
    ];
    const result = await computeBatchPosition(items, {
      platform,
      clippingRect: CLIPPING,
    });
    assert.deepEqual(result.order, ['high', 'stuck', 'tall']);
    assert.equal(result.results.high.feasible, true);
    // "stuck" can only cover another anchor's protected rect.
    assert.equal(result.results.stuck.feasible, false);
    assert.deepEqual(result.results.stuck.conflicts, [
      {type: 'protected', id: 'high', area: 100},
    ]);
    assert.deepEqual(result.results.stuck.overflow, {
      top: -45,
      right: -330,
      bottom: -345,
      left: -50,
    });
    // "tall" cannot fit inside the clipping rect.
    assert.equal(result.results.tall.feasible, false);
    assert.deepEqual(result.results.tall.conflicts, [
      {type: 'clipping', side: 'bottom', amount: 40},
    ]);
    assert.equal(result.results.tall.overflow.bottom, 40);
  }

  // --- 5. Middleware resets are bounded per candidate and cannot stall the
  // batch; the single-item default bound (50) is unchanged.
  {
    const reference = {el: 'r-loop'};
    const floating = {el: 'f-loop', style: {}};
    const referenceRects = new Map([[reference, {x: 10, y: 10, width: 20, height: 10}]]);
    const floatingDims = new Map([[floating, {width: 20, height: 10}]]);
    const platform = createCorePlatform({
      referenceRects,
      floatingDims,
      clippingRect: CLIPPING,
      counters: createCounters(),
    });
    let calls = 0;
    const loop = {name: 'loop', fn: () => (calls++, {reset: {}})};
    const result = await computeBatchPosition(
      [{id: 'loopy', reference, floating, placements: ['bottom'], middleware: [loop]}],
      {platform, clippingRect: CLIPPING, maxResets: 3},
    );
    assert.equal(calls, 4);
    assert.equal(result.results.loopy.placement, 'bottom');

    let singleCalls = 0;
    const singleLoop = {name: 'loop', fn: () => (singleCalls++, {reset: {}})};
    await computePosition(reference, floating, {
      placement: 'bottom',
      middleware: [singleLoop],
      platform,
    });
    assert.equal(singleCalls, 51);

    let boundedCalls = 0;
    const boundedLoop = {name: 'loop', fn: () => (boundedCalls++, {reset: {}})};
    await computePosition(reference, floating, {
      placement: 'bottom',
      middleware: [boundedLoop],
      platform,
      maxResets: 2,
    });
    assert.equal(boundedCalls, 3);
  }

  // --- 6. DOM entry: same layout as core, each element's rects read once,
  // no style writes until apply() commits them in one pass.
  {
    const scenario = createScenario();
    const counters = createCounters();
    const platform = createDOMPlatform({...scenario, counters});
    const domItems = scenario.items.map((item) => ({
      ...item,
      middleware: item.id === 'delta' ? [offsetDOM(2)] : item.middleware,
    }));
    const result = await computeBatchPositionDOM(domItems, {
      platform,
      clippingRect: scenario.clippingRect,
      previous: {delta: {x: 200, y: 112}},
    });
    assert.deepEqual({order: result.order, results: result.results}, EXPECTED_BASE);
    for (const reference of Object.values(scenario.references)) {
      assert.equal(counters.getElementRects.get(reference) ?? 0, 1);
    }
    for (const floating of Object.values(scenario.floatings)) {
      assert.equal(counters.getDimensions.get(floating) ?? 0, 1);
      assert.deepEqual(floating.style, {});
    }
    result.apply();
    for (const item of domItems) {
      const itemResult = result.results[item.id];
      assert.deepEqual(item.floating.style, {
        position: 'absolute',
        left: `${itemResult.x}px`,
        top: `${itemResult.y}px`,
      });
    }
  }

  // --- 7. DOM entry: batch layout is stable under ancestor scaling.
  {
    const scenario = createScenario();
    const platform = createDOMPlatform({...scenario, counters: createCounters(), scale: 2});
    const result = await computeBatchPositionDOM(scenario.items, {
      platform,
      clippingRect: scenario.clippingRect,
      previous: {delta: {x: 200, y: 112}},
    });
    assert.deepEqual({order: result.order, results: result.results}, EXPECTED_BASE);
  }

  // --- 8. DOM entry: batch layout shifts uniformly after scrolling.
  {
    const scenario = createScenario({scrollY: 40});
    const platform = createDOMPlatform({...scenario, counters: createCounters()});
    const result = await computeBatchPositionDOM(scenario.items, {
      platform,
      clippingRect: scenario.clippingRect,
      previous: {delta: {x: 200, y: 152}},
    });
    const expected = structuredClone(EXPECTED_BASE);
    for (const id of Object.keys(expected.results)) {
      expected.results[id].y += 40;
    }
    assert.deepEqual({order: result.order, results: result.results}, expected);
  }

  // --- 9. Single-item APIs are unchanged.
  {
    const platform = {
      getElementRects: async () => ({
        reference: {x: 10, y: 20, width: 40, height: 10},
        floating: {x: 0, y: 0, width: 20, height: 8},
      }),
      getClippingRect: async () => ({x: 0, y: 0, width: 100, height: 100}),
      getDimensions: async () => ({width: 20, height: 8}),
      isRTL: async () => false,
    };
    const coreResult = await computePosition({}, {}, {placement: 'bottom', platform});
    assert.equal(coreResult.x, 20);
    assert.equal(coreResult.y, 30);
    assert.equal(coreResult.placement, 'bottom');

    const domResult = await computePositionDOM({}, {}, {placement: 'bottom', platform});
    assert.equal(domResult.x, 20);
    assert.equal(domResult.y, 30);
    assert.equal(domResult.placement, 'bottom');

    // flip middleware still flips when the initial placement overflows.
    const reference = {el: 'r-flip'};
    const floating = {el: 'f-flip'};
    const flipPlatform = {
      getElementRects: async () => ({
        reference: {x: 40, y: 80, width: 20, height: 10},
        floating: {x: 0, y: 0, width: 20, height: 20},
      }),
      getClippingRect: async () => ({x: 0, y: 0, width: 100, height: 100}),
      getDimensions: async () => ({width: 20, height: 20}),
      isRTL: async () => false,
    };
    const flipped = await computePosition(reference, floating, {
      placement: 'bottom',
      middleware: [flip()],
      platform: flipPlatform,
    });
    assert.equal(flipped.placement, 'top');
    assert.equal(flipped.y, 60);
  }

  check(true, 'all batch layout contracts executed');
};
