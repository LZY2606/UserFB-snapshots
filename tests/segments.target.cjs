/*
 * Segment (marked group) regression tests.
 * Drives the real built component: numeric API for ripple/snap/history and the
 * component's own mouse handlers for interaction. No parallel number-only
 * scheduler is used.
 */
const assert = require('node:assert/strict');
const { build } = require('../task_support/build.cjs');
const { group, check } = require('../task_support/check.cjs');

const M = build();

function headless(t) {
  t._canvas = {
    clientWidth: 800,
    clientHeight: 400,
    width: 800,
    height: 400,
    style: {},
    getBoundingClientRect() {
      return { left: 0, top: 0, width: 800, height: 400 };
    },
    addEventListener() {},
    removeEventListener() {},
  };
  t._scrollContainer = {
    scrollLeft: 0,
    scrollTop: 0,
    clientWidth: 800,
    clientHeight: 400,
    addEventListener() {},
    removeEventListener() {},
  };
  t._container = {};
  t._ctx = { canvas: t._canvas, setTransform() {} };
  // Canvas painting is browser-only; geometry and transactions still run for real.
  t.redraw = () => {};
  return t;
}

function newTimeline() {
  const t = headless(new M.Timeline());
  t._options = {
    ...t._options,
    min: 0,
    max: 100000,
    stepPx: 10,
    stepVal: 10,
    snapEnabled: false,
    leftMargin: 0,
    headerHeight: 30,
  };
  // Normalize zoom so one timeline unit is one pixel (setZoom still changes it).
  t._currentZoom = 1;
  // Tests drive repeated presses without real time passing; disable double-click detection.
  t._consts.doubleClickTimeoutMs = 0;
  return t;
}

// spec: array of rows, each an array of [id, start, end, locked?]
function buildModel(spec) {
  const rows = spec.map((rowSpec) => {
    const keyframes = [];
    rowSpec.forEach(([id, start, end, locked]) => {
      const group = { style: {}, segment: { id, locked: locked === true } };
      keyframes.push({ val: start, group });
      keyframes.push({ val: end, group });
    });
    return { keyframes };
  });
  return { rows };
}

function positions(t) {
  return t.segmentSnapshot().segments.map((s) => [s.id, s.start, s.end]);
}

function mouseEvent(x, y, extra) {
  return Object.assign(
    { clientX: x, clientY: y, shiftKey: false, ctrlKey: false, metaKey: false, buttons: 1, preventDefault() {} },
    extra || {},
  );
}

function groupRect(t, row, id) {
  const vm = t._generateViewModel();
  const groupVm = vm.rowsViewModels[row].groupsViewModels.find((g) => g.groupModel.segment.id === id);
  return groupVm.size;
}

function keyframePoint(t, row, val) {
  const vm = t._generateViewModel();
  const rowVm = vm.rowsViewModels[row];
  return { x: Math.round(t._toScreenPx(val)), y: Math.round(rowVm.size.y + rowVm.size.height / 2) };
}

// ---------------------------------------------------------------------------
group('ripple', () => {
  // Exact numeric example from the specification.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
      ['C', 20, 24],
      ['D', 25, 30],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'B']);
    t.beginSegmentDrag('A');
    const preview = t.previewSegmentDrag(15);
    check(preview.blocked === false, 'canonical drag must be feasible');
    check(preview.snap === null, 'snap disabled must not produce a snap');
    t.endSegmentDrag();
    assert.deepEqual(
      positions(t),
      [
        ['A', 15, 23],
        ['B', 27, 30],
        ['C', 23, 27],
        ['D', 30, 35],
      ],
      'selected move with right-only ripple',
    );
    check(true, 'canonical ripple endpoints match');
  }

  // Multi-track common displacement keeps lengths and spacing, ripple is per track.
  {
    const t = newTimeline();
    t._model = buildModel([
      [
        ['A', 0, 8],
        ['B', 12, 16],
      ],
      [
        ['E', 0, 5],
        ['F', 10, 14],
      ],
    ]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'E']);
    t.beginSegmentDrag('A');
    check(t.previewSegmentDrag(10).blocked === false, 'cross-track drag feasible');
    t.endSegmentDrag();
    const snap = t.segmentSnapshot();
    const row0 = snap.segments.filter((s) => s.row === 0).map((s) => [s.id, s.start, s.end]);
    const row1 = snap.segments.filter((s) => s.row === 1).map((s) => [s.id, s.start, s.end]);
    assert.deepEqual(row0, [
      ['A', 10, 18],
      ['B', 18, 22],
    ]);
    assert.deepEqual(row1, [
      ['E', 10, 15],
      ['F', 15, 19],
    ]);
    check(true, 'both tracks moved by the same delta and rippled independently');
  }

  // Different lengths and a cascading ripple across several remaining segments.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 4],
      ['B', 6, 8],
      ['C', 10, 13],
      ['D', 15, 17],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    check(t.previewSegmentDrag(5).blocked === false, 'cascade drag feasible');
    t.endSegmentDrag();
    assert.deepEqual(
      positions(t),
      [
        ['A', 5, 9],
        ['B', 9, 11],
        ['C', 11, 14],
        ['D', 15, 17],
      ],
      'cascade pushes B then C while D stays put',
    );
    check(true, 'cascade ordering and differing lengths preserved');
  }

  // A long remaining segment cascades over two separate selected intervals.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 2],
      ['B', 4, 6],
      ['R', 7, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'B']);
    t.beginSegmentDrag('A');
    check(t.previewSegmentDrag(6).blocked === false, 'multi-interval cascade feasible');
    t.endSegmentDrag();
    assert.deepEqual(
      positions(t),
      [
        ['A', 6, 8],
        ['B', 10, 12],
        ['R', 12, 20],
      ],
      'R first clears A then B, ending after both selected intervals',
    );
    check(true, 'cascade restarts overlap checks after every right shift');
  }

  // Locked barrier on one row is atomic across every row: no partial moves
  // survive on the other tracks when one candidate is infeasible.
  {
    const t = newTimeline();
    t._model = buildModel([
      [
        ['A', 0, 8],
        ['B', 12, 15],
      ],
      [
        ['E', 0, 5],
        ['L', 10, 14, true],
      ],
    ]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'E']);
    t.beginSegmentDrag('A');
    // Row 1 would have to move locked L, so the whole candidate is rejected.
    const result = t.previewSegmentDrag(12);
    check(result.blocked === true, 'one locked row blocks the cross-track candidate');
    const snapshot = t.segmentSnapshot();
    const row0 = snapshot.segments.filter((s) => s.row === 0).map((s) => [s.id, s.start, s.end]);
    const row1 = snapshot.segments.filter((s) => s.row === 1).map((s) => [s.id, s.start, s.end]);
    assert.deepEqual(row0, [
      ['A', 0, 8],
      ['B', 12, 15],
    ]);
    assert.deepEqual(row1, [
      ['E', 0, 5],
      ['L', 10, 14],
    ]);
    check(true, 'no partial movement is left on the otherwise feasible row');
  }

  // Locked barrier: a locked segment that would have to move makes the whole
  // candidate infeasible on every row and leaves the model untouched.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
      ['C', 20, 24],
      ['D', 25, 30, true],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'B']);
    t.beginSegmentDrag('A');
    const blocked = t.previewSegmentDrag(15);
    check(blocked.blocked === true, 'locked D makes the delta-15 candidate infeasible');
    assert.deepEqual(
      positions(t),
      [
        ['A', 0, 8],
        ['B', 12, 15],
        ['C', 20, 24],
        ['D', 25, 30],
      ],
      'blocked preview keeps every endpoint',
    );
    t.endSegmentDrag();
    check(t.segmentSnapshot().undoDepth === 0, 'blocked-only gesture records no history');
  }

  // Validation rejects illegal segments without mutating the model.
  {
    const nanModel = { rows: [{ keyframes: [{ val: 0, group: { style: {}, segment: { id: 'A' } } }, { val: NaN, group: { style: {}, segment: { id: 'A' } } }] }] };
    const overlapModel = buildModel([[
      ['A', 0, 8],
      ['B', 4, 10],
    ]]);
    const illegal = [
      buildModel([[['A', 10, 10]]]),
      nanModel,
      buildModel([[['A', 0, 4]], [['A', 9, 12]]]),
      overlapModel,
    ];
    let rejected = 0;
    for (const model of illegal) {
      const t = newTimeline();
      t._model = model;
      const before = JSON.stringify(model.rows[0].keyframes.map((k) => k.val));
      try {
        t.enableSegmentEditing();
      } catch (error) {
        rejected++;
        check(JSON.stringify(t._model.rows[0].keyframes.map((k) => k.val)) === before, 'model untouched after error');
      }
    }
    check(rejected === 4, 'zero length, non-finite, duplicate id and overlap rules are enforced');
  }

  // Component wide max bound: an illegal initial segment fails to enable, and a
  // drag that would cross the bound is infeasible.
  {
    const t = newTimeline();
    t._options.max = 20;
    t._model = buildModel([[['A', 0, 8], ['B', 12, 18]]]);
    let enableThrew = false;
    try {
      t.enableSegmentEditing({ snapPixels: 0 });
    } catch {
      enableThrew = true;
    }
    check(enableThrew === false, 'initial segments within the component max are accepted');
    t.setSegmentSelection(['B']);
    t.beginSegmentDrag('B');
    const result = t.previewSegmentDrag(5);
    check(result.blocked === true, 'crossing the component max makes the candidate infeasible');
    assert.deepEqual(positions(t).find((s) => s[0] === 'B'), ['B', 12, 18]);
    t.endSegmentDrag();
    check(t.segmentSnapshot().undoDepth === 0, 'infeasible gesture leaves no history');
  }
});

// ---------------------------------------------------------------------------
group('snap', () => {
  // Edges within snapPixels align to an unselected guide.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 10],
      ['G', 20, 24],
    ]]);
    t.enableSegmentEditing({ snapPixels: 6 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    const result = t.previewSegmentDrag(7);
    check(result.blocked === false, 'snap candidate feasible');
    assert.deepEqual(result.snap, { movingId: 'A', movingEdge: 'end', guideId: 'G', guideEdge: 'start' });
    t.endSegmentDrag();
    assert.deepEqual(positions(t), [
      ['A', 10, 20],
      ['G', 20, 24],
    ]);
    check(true, 'moving end snapped onto the guide start (half open touch)');
  }

  // Nearest snap is blocked by a locked segment; a farther (still within
  // snapPixels) feasible snap is selected instead.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 10],
      ['L', 30, 36, true],
    ]]);
    t.enableSegmentEditing({ snapPixels: 6 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    // Raw delta 30 parks A on [30,40): it overlaps locked L and is infeasible.
    // The 4px snap (A.end -> L.end, delta 26) would also overlap L, while the
    // 6px snap (A.start -> L.end, delta 36) fits right after the lock.
    const result = t.previewSegmentDrag(30);
    check(result.blocked === false, 'a farther feasible snap rescues the blocked raw delta');
    check(result.delta === 36, 'nearest infeasible snap is skipped in favour of the farther one');
    assert.deepEqual(result.snap, { movingId: 'A', movingEdge: 'start', guideId: 'L', guideEdge: 'end' });
    t.endSegmentDrag();
    assert.deepEqual(positions(t), [
      ['A', 36, 46],
      ['L', 30, 36],
    ]);
    check(true, 'feasible farther snap chosen, locked guide never moved');
  }

  // Corrections beyond snapPixels are ignored.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 10],
      ['G', 20, 24],
    ]]);
    t.enableSegmentEditing({ snapPixels: 6 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    const result = t.previewSegmentDrag(2);
    check(result.snap === null, '8px gap is outside the snap radius');
    t.endSegmentDrag();
    assert.deepEqual(positions(t)[0], ['A', 2, 12]);
    check(true, 'raw delta applied without snapping');
  }

  // snapPixels is converted with the current zoom: a 4-unit correction is 4px
  // at zoom 1 but 8px at zoom 0.5 (px per unit doubles), so it stops snapping.
  {
    const spec = () => buildModel([[
      ['A', 0, 12],
      ['G', 30, 36],
    ]]);
    const t1 = newTimeline();
    t1._model = spec();
    t1.enableSegmentEditing({ snapPixels: 6 });
    t1.setSegmentSelection(['A']);
    t1.beginSegmentDrag('A');
    const atZoom1 = t1.previewSegmentDrag(14);
    check(atZoom1.snap !== null && atZoom1.delta === 18, 'snaps at zoom 1 (4px correction)');
    t1.endSegmentDrag();

    const t2 = newTimeline();
    t2._model = spec();
    t2.enableSegmentEditing({ snapPixels: 6 });
    t2.setZoom(0.5);
    t2.setSegmentSelection(['A']);
    t2.beginSegmentDrag('A');
    const atZoom2 = t2.previewSegmentDrag(14);
    check(atZoom2.snap === null && atZoom2.delta === 14, 'no snap at zoom 0.5 (8px correction)');
    t2.endSegmentDrag();
    assert.deepEqual(positions(t2)[0], ['A', 14, 26]);
    check(true, 'snap radius scales with zoom');
  }
});

// ---------------------------------------------------------------------------
group('history', () => {
  // Selected and passive moves become one undoable entry.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
      ['C', 20, 24],
      ['D', 25, 30],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    check(t.undoSegmentEdit() === false && t.redoSegmentEdit() === false, 'empty stacks return false');
    t.setSegmentSelection(['A', 'B']);
    t.beginSegmentDrag('A');
    t.previewSegmentDrag(15);
    t.endSegmentDrag();
    check(t.segmentSnapshot().undoDepth === 1, 'one history entry for the whole gesture');
    check(t.undoSegmentEdit() === true, 'undo succeeds');
    assert.deepEqual(
      positions(t),
      [
        ['A', 0, 8],
        ['B', 12, 15],
        ['C', 20, 24],
        ['D', 25, 30],
      ],
      'undo restores passive ripple endpoints too',
    );
    check(t.redoSegmentEdit() === true, 'redo succeeds');
    assert.deepEqual(
      positions(t),
      [
        ['A', 15, 23],
        ['B', 27, 30],
        ['C', 23, 27],
        ['D', 30, 35],
      ],
      'redo replays the recorded endpoints exactly',
    );
  }

  // A new commit clears the redo branch.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    t.previewSegmentDrag(2);
    t.endSegmentDrag();
    t.undoSegmentEdit();
    check(t.segmentSnapshot().redoDepth === 1, 'redo available after undo');
    t.beginSegmentDrag('A');
    t.previewSegmentDrag(1);
    t.endSegmentDrag();
    check(t.segmentSnapshot().redoDepth === 0, 'new commit clears redo');
    check(t.redoSegmentEdit() === false, 'redo stack is empty after a fresh commit');
  }

  // A gesture without any real endpoint change records nothing.
  {
    const t = newTimeline();
    t._model = buildModel([[['A', 0, 8]]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    const result = t.previewSegmentDrag(0);
    check(result.blocked === false && result.delta === 0, 'identity preview is feasible');
    t.endSegmentDrag();
    check(t.segmentSnapshot().undoDepth === 0, 'no endpoint change means no history entry');
    check(t.undoSegmentEdit() === false, 'nothing to undo after a no-op gesture');
  }

  // Locked segments cannot be selected.
  {
    const t = newTimeline();
    t._model = buildModel([[['A', 0, 8], ['L', 12, 15, true]]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    let lockedRejected = false;
    try {
      t.setSegmentSelection(['L']);
    } catch {
      lockedRejected = true;
    }
    check(lockedRejected, 'setSegmentSelection rejects a locked segment');
    check(t.segmentSnapshot().segments.every((s) => s.selected === false), 'no selection was created for the lock');
  }

  // Cancel restores every endpoint and records nothing.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
      ['C', 20, 24],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'B']);
    t.beginSegmentDrag('A');
    t.previewSegmentDrag(10);
    const cancelled = t.endSegmentDrag(true);
    check(cancelled.delta === 0, 'cancel reports the identity delta');
    assert.deepEqual(
      positions(t),
      [
        ['A', 0, 8],
        ['B', 12, 15],
        ['C', 20, 24],
      ],
      'cancel restores all press endpoints',
    );
    check(t.segmentSnapshot().undoDepth === 0, 'cancel pushes no history');
  }

  // Model/selection are locked while a gesture is active.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    let selectionBlocked = false;
    let beginBlocked = false;
    try {
      t.setSegmentSelection(['B']);
    } catch {
      selectionBlocked = true;
    }
    try {
      t.beginSegmentDrag('B');
    } catch {
      beginBlocked = true;
    }
    check(selectionBlocked, 'selection cannot change during an active drag');
    check(beginBlocked, 'a second drag cannot start during an active drag');
    t.endSegmentDrag(true);
  }

  // Replacing the model cancels the gesture and clears selection and history.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A']);
    t.beginSegmentDrag('A');
    t.previewSegmentDrag(3);
    t.endSegmentDrag();
    check(t.segmentSnapshot().undoDepth === 1, 'history exists before replacing the model');
    const next = buildModel([[['X', 1, 5]]]);
    t.setModel(next);
    const snapshot = t.segmentSnapshot();
    check(snapshot.undoDepth === 0 && snapshot.redoDepth === 0, 'history cleared with the model');
    check(snapshot.segments.every((s) => s.selected === false), 'selection cleared with the model');
    check(t.undoSegmentEdit() === false, 'old records cannot act on the new model');
  }
});

// ---------------------------------------------------------------------------
group('interaction', () => {
  // Full mouse down/move/up through the component's own handlers performs a
  // ripple drag and emits the production keyframe change transaction.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
      ['C', 20, 24],
      ['D', 25, 30],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    let changeEvents = 0;
    t.on(M.TimelineEvents.KeyframeChanged, () => changeEvents++);
    const rect = groupRect(t, 0, 'A');
    const x = Math.round(rect.x + rect.width / 2);
    const y = Math.round(rect.y + rect.height / 2);
    t._handleMouseDownEvent(mouseEvent(x, y));
    check(t._segmentController.isActive(), 'mousedown on a group starts the segment gesture');
    t._handleMouseMoveEvent(mouseEvent(x + 15, y));
    t._handleMouseUpEvent(mouseEvent(x + 15, y));
    assert.deepEqual(
      positions(t),
      [
        ['A', 15, 23],
        ['B', 12, 15],
        ['C', 23, 27],
        ['D', 27, 32],
      ],
      'mouse drag runs the same ripple transaction',
    );
    check(changeEvents > 0, 'production keyframe change events were emitted');
    check(t.segmentSnapshot().undoDepth === 1, 'mouse drag is undoable as one entry');
  }

  // Cross-track selection dragged with the mouse moves every selected track.
  {
    const t = newTimeline();
    t._model = buildModel([
      [
        ['A', 0, 8],
        ['B', 12, 16],
      ],
      [
        ['E', 0, 5],
        ['F', 10, 14],
      ],
    ]);
    t.enableSegmentEditing({ snapPixels: 0 });
    t.setSegmentSelection(['A', 'E']);
    const rect = groupRect(t, 0, 'A');
    const x = Math.round(rect.x + 4);
    const y = Math.round(rect.y + rect.height / 2);
    t._handleMouseDownEvent(mouseEvent(x, y));
    t._handleMouseMoveEvent(mouseEvent(x + 10, y));
    t._handleMouseUpEvent(mouseEvent(x + 10, y));
    const snapshot = t.segmentSnapshot();
    assert.deepEqual(
      snapshot.segments.filter((s) => s.row === 0).map((s) => [s.id, s.start, s.end]),
      [
        ['A', 10, 18],
        ['B', 18, 22],
      ],
    );
    assert.deepEqual(
      snapshot.segments.filter((s) => s.row === 1).map((s) => [s.id, s.start, s.end]),
      [
        ['E', 10, 15],
        ['F', 15, 19],
      ],
    );
    check(true, 'mouse drag moves selected segments on every row');
  }

  // Pressing an endpoint keyframe moves the whole segment: endpoints cannot
  // be pulled apart individually.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    const point = keyframePoint(t, 0, 8);
    t._handleMouseDownEvent(mouseEvent(point.x, point.y));
    check(t._segmentController.isActive(), 'press on an endpoint still drives the segment group');
    t._handleMouseMoveEvent(mouseEvent(point.x + 5, point.y));
    t._handleMouseUpEvent(mouseEvent(point.x + 5, point.y));
    const a = t.segmentSnapshot().segments.find((s) => s.id === 'A');
    check(a.end - a.start === 8, 'segment length is preserved by an endpoint press');
    assert.deepEqual([a.start, a.end], [5, 13]);
    check(true, 'both endpoints moved together');
  }

  // Locked segments never start a gesture or change on press.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['L', 12, 15, true],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    const rect = groupRect(t, 0, 'L');
    const x = Math.round(rect.x + rect.width / 2);
    const y = Math.round(rect.y + rect.height / 2);
    t._handleMouseDownEvent(mouseEvent(x, y));
    t._handleMouseUpEvent(mouseEvent(x, y));
    check(t._segmentController.isActive() === false, 'locked segment cannot begin a drag');
    const locked = t.segmentSnapshot().segments.find((s) => s.id === 'L');
    assert.deepEqual([locked.start, locked.end], [12, 15]);
    check(true, 'locked endpoints are unchanged after press');
  }

  // Zoom and horizontal scroll keep pointer-to-time correspondence.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    const rect = groupRect(t, 0, 'A');
    const x = Math.round(rect.x + 4);
    const y = Math.round(rect.y + rect.height / 2);
    t._handleMouseDownEvent(mouseEvent(x, y));
    const pressVal = t._startPosMouseArgs.originalVal;
    t.setZoom(2);
    t.scrollLeft = 40;
    const targetScreenX = Math.round(t._toScreenPx(pressVal + 6));
    t._handleMouseMoveEvent(mouseEvent(targetScreenX, y));
    t._handleMouseUpEvent(mouseEvent(targetScreenX, y));
    const a = t.segmentSnapshot().segments.find((s) => s.id === 'A');
    assert.deepEqual([a.start, a.end], [6, 14]);
    check(true, 'delta is computed from press time coordinates after zoom and scroll');
  }

  // Escape cancels the mouse gesture and a subsequent drag works normally.
  {
    const t = newTimeline();
    t._model = buildModel([[
      ['A', 0, 8],
      ['B', 12, 15],
    ]]);
    t.enableSegmentEditing({ snapPixels: 0 });
    const rect = groupRect(t, 0, 'A');
    const x = Math.round(rect.x + 4);
    const y = Math.round(rect.y + rect.height / 2);
    t._handleMouseDownEvent(mouseEvent(x, y));
    t._handleMouseMoveEvent(mouseEvent(x + 10, y));
    t._handleKeyDown({ key: 'Escape' });
    check(t.segmentSnapshot().active === false, 'escape ends the active gesture');
    assert.deepEqual(
      positions(t),
      [
        ['A', 0, 8],
        ['B', 12, 15],
      ],
      'escape restores the press endpoints',
    );
    t._handleMouseDownEvent(mouseEvent(x, y));
    t._handleMouseMoveEvent(mouseEvent(x + 3, y));
    t._handleMouseUpEvent(mouseEvent(x + 3, y));
    assert.deepEqual(
      positions(t),
      [
        ['A', 3, 11],
        ['B', 12, 15],
      ],
      'dragging again after cancel works',
    );
    check(true, 're-drag after cancellation is supported');
  }

  // Ordinary keyframes keep their original interaction while segment editing is on.
  {
    const t = newTimeline();
    const segmentGroup = { style: {}, segment: { id: 'A' } };
    t._model = {
      rows: [
        {
          keyframes: [
            { val: 0, group: segmentGroup },
            { val: 8, group: segmentGroup },
            { val: 20 },
          ],
        },
      ],
    };
    t.enableSegmentEditing({ snapPixels: 0 });
    const point = keyframePoint(t, 0, 20);
    t._handleMouseDownEvent(mouseEvent(point.x, point.y));
    check(t._segmentController.isActive() === false, 'plain keyframe press does not start a segment gesture');
    t._handleMouseMoveEvent(mouseEvent(point.x + 5, point.y));
    t._handleMouseUpEvent(mouseEvent(point.x + 5, point.y));
    assert.equal(t._model.rows[0].keyframes[2].val, 25, 'ordinary keyframe still drags independently');
    const a = t.segmentSnapshot().segments.find((s) => s.id === 'A');
    assert.deepEqual([a.start, a.end], [0, 8], 'marked segment is untouched by an ordinary keyframe drag');
    check(true, 'plain keyframe interaction is preserved');
  }
});
