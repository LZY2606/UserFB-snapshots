'use strict';

// Deterministic tests for dragula's asynchronous drop-approval feature.
//
// Run with:  node test/async-approval.cjs
// (or:       node --test test/async-approval.cjs)
//
// The scenarios are scripted with controlled Promise deferreds so completion
// order is deterministic:
//   1. a drop into the template board parks a `gu-pending` placeholder and
//      emits `pending` (never `drop`) until the Promise settles;
//   2. the second operation is approved first and commits at its live slot;
//   3. the first operation is rejected afterwards and removes only itself;
//   4. approval after later inserts commits at the placeholder's current
//      position (no stale-sibling reinsertion);
//   5. deleting / replacing the target container settles the operation as
//      `lost` and a later operation is unaffected;
//   6. explicit cancellation (handle / `cancelPending` / `cancel`) removes
//      only the targeted placeholder;
//   7. `destroy` removes every pending placeholder and completes each op;
//   8. the legacy synchronous `accepts` / move paths are unchanged;
//   9. the full pointer-event copy/template flow keeps the source templates
//      consumed-never, tears down the mirror, and supports overlapping waits.

var test = require('node:test');
var assert = require('node:assert/strict');
var envHelper = require('./lib/async-approval-env.cjs');

function createApprovalDrake (env, options) {
  var controls = new Map();
  var events = [];
  var drake = env.dragula(
    [env.$('templates'), env.$('board'), env.$('shelf')],
    Object.assign({
      approve: function (el, target, source, sibling, op) {
        var control = env.deferred();
        controls.set(op.id, control);
        return control.promise;
      }
    }, options || {})
  );
  ['pending', 'dropPending', 'pendingDrop', 'approved', 'rejected',
    'pendingCancel', 'pendingEnd', 'drop', 'cancel', 'dragend', 'shadow',
    'over', 'out', 'cloned'].forEach(function (name) {
    drake.on(name, function () {
      events.push({ name: name, args: Array.prototype.slice.call(arguments) });
    });
  });
  return { drake: drake, controls: controls, events: events };
}

function defaultRects (env) {
  var map = new Map();
  function put (id, left, top, width, height) {
    var el = env.$(id);
    if (el) {
      map.set(el, { left: left, top: top, width: width, height: height });
    }
  }
  put('templates', 0, 0, 220, 260);
  put('tpl-a', 10, 10, 200, 44);
  put('tpl-b', 10, 64, 200, 44);
  put('tpl-c', 10, 118, 200, 44);
  put('board', 280, 0, 280, 260);
  put('piece-0', 290, 10, 260, 44);
  put('shelf', 0, 300, 220, 120);
  put('shelf-item', 10, 310, 200, 44);
  return map;
}

test('pending drop shows placeholder + pending event, and withholds drop', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var tplA = env.$('tpl-a');
  var board = env.$('board');
  var templates = env.$('templates');

  var pendingAlias = [];
  drake.on('dropPending', function () { pendingAlias.push(arguments[4]); });

  drake.start(tplA);
  board.insertBefore(tplA, board.firstChild); // previewed position: before piece-0
  drake.end();

  // Synchronous contract right after the drop call.
  assert.equal(drake.dragging, false, 'gesture ends so another drag can start');
  assert.equal(drake.getPending().length, 1);
  var op = drake.getPending()[0];
  assert.match(op.id, /^dragula-pending-\d+$/, 'op has a stable id');
  assert.equal(op.state, 'pending');
  assert.equal(op.placeholder, tplA);
  assert.equal(op.target, board);
  assert.equal(op.source, templates);
  assert.equal(tplA.classList.contains('gu-pending'), true, 'placeholder is tagged');
  assert.equal(board.contains(tplA), true);
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 0,
    'no success drop before approval');
  assert.equal(rec.events.filter(function (e) { return e.name === 'pending'; }).length, 1);

  var pendingRecord = rec.events.filter(function (e) { return e.name === 'pending'; })[0];
  assert.equal(pendingRecord.args[0], tplA);
  assert.equal(pendingRecord.args[1], board);
  assert.equal(pendingRecord.args[2], templates);
  assert.equal(pendingRecord.args[4], op, '5th argument is the pending handle');
  assert.equal(pendingAlias[0], op, 'alias event carries the same handle');
  assert.ok(rec.events.some(function (e) { return e.name === 'dragend'; }),
    'the drag gesture itself still emits dragend');

  await env.flush();
  assert.equal(drake.getPending().length, 1, 'still waiting on unresolved Promise');
  drake.destroy();
});

test('approval true commits once at the live position and emits standard drop', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var board = env.$('board');
  var piece0 = env.$('piece-0');

  drake.start(a);
  board.insertBefore(a, piece0); // [a, piece-0]
  drake.end();
  var op = drake.getPending()[0];

  // A later page update inserts another node after the placeholder.
  var later = env.document.createElement('div');
  later.id = 'later-x';
  board.appendChild(later); // [a, piece-0, later-x]

  rec.controls.get(op.id).resolve(true);
  await env.flush();

  assert.equal(op.state, 'approved');
  assert.equal(drake.getPending().length, 0);
  assert.equal(a.classList.contains('gu-pending'), false, 'pending class removed');
  assert.deepEqual(Array.prototype.map.call(board.children, function (n) { return n.id; }),
    ['tpl-a', 'piece-0', 'later-x']);

  var drops = rec.events.filter(function (e) { return e.name === 'drop'; });
  assert.equal(drops.length, 1, 'exactly one drop event');
  assert.equal(drops[0].args[0], a);
  assert.equal(drops[0].args[1], board);
  assert.equal(drops[0].args[2], env.$('templates'));
  assert.equal(drops[0].args[3], piece0, 'sibling is computed live, not a stale reference');
  assert.equal(rec.events.some(function (e) { return e.name === 'approved' && e.args[4] === op; }), true);

  // Exactly-once: late resolves / cancels cannot complete the op again.
  rec.controls.get(op.id).resolve(true);
  assert.equal(op.cancel(), false);
  assert.equal(drake.cancelPending(op.id), false);
  await env.flush();
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 1);
  assert.equal(board.contains(a), true);
  drake.destroy();
});

test('deterministic script: second op approves first, first op rejects later', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var b = env.$('tpl-b');
  var board = env.$('board');
  var piece0 = env.$('piece-0');

  var scriptOrder = [];
  drake.on('drop', function (el) { scriptOrder.push('drop:' + el.id); });
  drake.on('rejected', function (el) { scriptOrder.push('rejected:' + el.id); });

  // Operation 1: A lands before piece-0 -> [A, piece-0]
  drake.start(a);
  board.insertBefore(a, piece0);
  drake.end();
  var op1 = drake.getPending()[0];

  // Operation 2: B lands before piece-0 as well -> [A, B, piece-0]
  drake.start(b);
  board.insertBefore(b, piece0);
  drake.end();
  var op2 = drake.getPending().filter(function (o) { return o !== op1; })[0];

  assert.equal(drake.getPending().length, 2, 'two approvals wait concurrently');
  assert.deepEqual(Array.prototype.map.call(board.children, function (n) { return n.id; }),
    ['tpl-a', 'tpl-b', 'piece-0']);
  assert.notEqual(op1.id, op2.id);

  // --- Second operation completes first: approve -----------------------
  rec.controls.get(op2.id).resolve(true);
  await env.flush();

  assert.equal(op2.state, 'approved');
  assert.equal(op1.state, 'pending', 'first operation is still waiting');
  assert.equal(b.classList.contains('gu-pending'), false);
  assert.equal(a.classList.contains('gu-pending'), true);

  var dropB = rec.events.filter(function (e) { return e.name === 'drop'; }).pop();
  assert.equal(dropB.args[0], b);
  assert.equal(dropB.args[1], board);
  assert.equal(dropB.args[3], piece0, 'B commits at its current slot');
  assert.deepEqual(Array.prototype.map.call(board.children, function (n) { return n.id; }),
    ['tpl-a', 'tpl-b', 'piece-0'], 'approval does not reorder anything');

  // --- First operation completes later: reject -------------------------
  rec.controls.get(op1.id).resolve(false);
  await env.flush();

  assert.equal(op1.state, 'rejected');
  assert.equal(drake.getPending().length, 0);
  assert.equal(board.contains(a), false, 'rejected placeholder removed');
  assert.equal(board.contains(b), true, 'later operation element is untouched');
  assert.equal(board.contains(piece0), true);
  assert.deepEqual(Array.prototype.map.call(board.children, function (n) { return n.id; }),
    ['tpl-b', 'piece-0']);

  var rejectA = rec.events.filter(function (e) { return e.name === 'rejected'; })[0];
  assert.equal(rejectA.args[0], a);
  assert.equal(rejectA.args[3], op1);
  assert.equal(rejectA.args[4], 'rejected');
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 1,
    'only op2 ever emitted drop');

  assert.deepEqual(scriptOrder, ['drop:tpl-b', 'rejected:tpl-a'],
    'observable completion order is exactly the scripted order');
  drake.destroy();
});

test('approval of earlier op after later insert commits in place (no stale sibling)', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var b = env.$('tpl-b');
  var board = env.$('board');
  var piece0 = env.$('piece-0');

  // op1 (A) drops before piece-0; its captured reference is piece-0.
  drake.start(a);
  board.insertBefore(a, piece0);
  drake.end();
  var op1 = drake.getPending()[0];

  // op2 (B) later inserts between A and piece-0.
  drake.start(b);
  board.insertBefore(b, piece0);
  drake.end();
  var op2 = drake.getPending().filter(function (o) { return o !== op1; })[0];

  // Approve the LATER op first, then the EARLIER op.
  rec.controls.get(op2.id).resolve(true);
  await env.flush();
  rec.controls.get(op1.id).resolve(true);
  await env.flush();

  var dropA = rec.events.filter(function (e) {
    return e.name === 'drop' && e.args[0] === a;
  })[0];
  assert.ok(dropA, 'op1 eventually emits drop');
  // Live sibling of A is now B — using the stale captured `piece-0`
  // reference would have moved A after B.
  assert.equal(dropA.args[3], b);
  assert.deepEqual(Array.prototype.map.call(board.children, function (n) { return n.id; }),
    ['tpl-a', 'tpl-b', 'piece-0'], 'positions are preserved, no reinsertion jump');
  assert.equal(drake.getPending().length, 0);
  drake.destroy();
});

test('target container deleted: pending op settles lost and later op survives', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var b = env.$('tpl-b');
  var board = env.$('board');
  var shelf = env.$('shelf');

  drake.start(a);
  board.appendChild(a);
  drake.end();
  var op1 = drake.getPending()[0];

  drake.start(b);
  shelf.appendChild(b);
  drake.end();
  var op2 = drake.getPending().filter(function (o) { return o !== op1; })[0];

  // Page update removes the target container out from under op1.
  board.remove();
  await env.flush(6);

  assert.equal(op1.state, 'lost');
  assert.equal(drake.getPending().indexOf(op1), -1);
  assert.equal(env.document.contains(a), false, 'placeholder gone with target');
  var end1 = rec.events.filter(function (e) {
    return e.name === 'pendingEnd' && e.args[3] === op1;
  })[0];
  assert.ok(end1);
  assert.equal(end1.args[4], 'lost');
  assert.equal(end1.args[5], 'target-removed');
  var cancel1 = rec.events.filter(function (e) {
    return e.name === 'pendingCancel' && e.args[3] === op1;
  })[0];
  assert.equal(cancel1.args[4], 'target-removed');

  // The unrelated later operation in another container keeps waiting.
  assert.equal(op2.state, 'pending');
  assert.equal(shelf.contains(b), true);
  assert.equal(b.classList.contains('gu-pending'), true);

  // A late approval for the vanished target must not resurrect a drop.
  rec.controls.get(op1.id).resolve(true);
  await env.flush();
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 0);
  assert.equal(op1.state, 'lost');

  // Op2 still completes normally.
  rec.controls.get(op2.id).resolve(true);
  await env.flush();
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 1);
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; })[0].args[0], b);
  assert.equal(shelf.contains(b), true);
  drake.destroy();
});

test('target container replaced by a page update: pending op settles lost', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var board = env.$('board');

  drake.start(a);
  board.appendChild(a);
  drake.end();
  var op = drake.getPending()[0];

  // Another page update replaces the whole container node.
  var replacement = env.document.createElement('div');
  replacement.id = 'board-replacement';
  board.replaceWith(replacement);
  await env.flush(6);

  assert.equal(op.state, 'lost');
  assert.equal(drake.getPending().length, 0);
  assert.equal(env.document.contains(a), false);
  assert.equal(rec.events.some(function (e) {
    return e.name === 'pendingCancel' && e.args[4] === 'target-removed';
  }), true);
  drake.destroy();
});

test('explicit cancel removes only the targeted placeholder', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var b = env.$('tpl-b');
  var board = env.$('board');

  drake.start(a);
  board.appendChild(a);
  drake.end();
  var op1 = drake.getPending()[0];

  drake.start(b);
  board.appendChild(b);
  drake.end();
  var op2 = drake.getPending().filter(function (o) { return o !== op1; })[0];

  // Cancel op1 through its handle.
  assert.equal(op1.cancel('manual'), true);
  await env.flush();
  assert.equal(op1.state, 'canceled');
  assert.equal(board.contains(a), false);
  assert.equal(board.contains(b), true, 'later op placeholder survives');
  assert.equal(drake.getPending().length, 1);
  assert.equal(drake.getPending()[0], op2);

  var cancelEvent = rec.events.filter(function (e) {
    return e.name === 'pendingCancel' && e.args[3] === op1;
  })[0];
  assert.equal(cancelEvent.args[4], 'manual');

  // Cancel op2 through drake.cancelPending(id).
  assert.equal(drake.cancelPending(op2.id), true);
  await env.flush();
  assert.equal(op2.state, 'canceled');
  assert.equal(board.contains(b), false);
  assert.equal(drake.getPending().length, 0);

  // Bare drake.cancel() with no active gesture cancels the latest pending;
  // with none left it is a safe no-op.
  var c = env.$('tpl-c');
  drake.start(c);
  board.appendChild(c);
  drake.end();
  var op3 = drake.getPending()[0];
  drake.cancel();
  await env.flush();
  assert.equal(op3.state, 'canceled');
  assert.equal(board.contains(c), false);
  assert.doesNotThrow(function () { drake.cancel(); });
  drake.destroy();
});

test('destroy removes every pending placeholder and completes each op once', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var rec = createApprovalDrake(env);
  var drake = rec.drake;
  var a = env.$('tpl-a');
  var b = env.$('tpl-b');
  var board = env.$('board');
  var shelf = env.$('shelf');

  drake.start(a);
  board.appendChild(a);
  drake.end();
  var op1 = drake.getPending()[0];

  drake.start(b);
  shelf.appendChild(b);
  drake.end();
  var op2 = drake.getPending().filter(function (o) { return o !== op1; })[0];

  assert.doesNotThrow(function () { drake.destroy(); });
  assert.equal(drake.getPending().length, 0);
  assert.equal(env.document.contains(a), false, 'op1 placeholder removed');
  assert.equal(env.document.contains(b), false, 'op2 placeholder removed');
  assert.equal(op1.state, 'destroyed');
  assert.equal(op2.state, 'destroyed');
  assert.equal(rec.events.filter(function (e) {
    return e.name === 'pendingCancel' && e.args[4] === 'destroy';
  }).length, 2);

  // Destroy is idempotent and late Promise settlement is ignored.
  assert.doesNotThrow(function () { drake.destroy(); });
  rec.controls.get(op1.id).resolve(true);
  rec.controls.get(op2.id).resolve(false);
  await env.flush();
  assert.equal(rec.events.filter(function (e) { return e.name === 'drop'; }).length, 0);
});

test('without approve, synchronous drop/move behavior is unchanged', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var drops = [];
  var pendings = [];
  var drake = env.dragula([env.$('templates'), env.$('board')], {
    accepts: function (el, target) { return target === env.$('board'); }
  });
  drake.on('drop', function () { drops.push(Array.prototype.slice.call(arguments)); });
  drake.on('pending', function () { pendings.push(arguments); });

  var a = env.$('tpl-a');
  var board = env.$('board');
  drake.start(a);
  board.appendChild(a);
  drake.end();

  // Synchronous emission, no pending phase.
  assert.equal(drops.length, 1);
  assert.equal(drops[0][0], a);
  assert.equal(drops[0][1], board);
  assert.equal(pendings.length, 0);
  assert.equal(a.classList.contains('gu-pending'), false);
  assert.equal(drake.getPending().length, 0);
  assert.equal(drake.dragging, false);
  drake.destroy();
});

test('full pointer flow with copy templates: source never consumed, mirror torn down, overlapping waits', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });
  env.installHitTesting(defaultRects(env));

  var controls = new Map();
  var drops = [];
  var pendings = [];
  var drake = env.dragula([env.$('templates'), env.$('board')], {
    copy: function (el, source) { return source === env.$('templates'); },
    accepts: function (el, target, source) { return target === env.$('board'); },
    approve: function (el, target, source, sibling, op) {
      var control = env.deferred();
      controls.set(op.id, control);
      return control.promise;
    }
  });
  drake.on('drop', function () { drops.push(Array.prototype.slice.call(arguments)); });
  drake.on('pending', function () { pendings.push({ args: Array.prototype.slice.call(arguments) }); });

  var templates = env.$('templates');
  var board = env.$('board');
  var tplA = env.$('tpl-a');
  var tplB = env.$('tpl-b');

  // --- First real drag: Template A -> board -----------------------------
  env.simulateDrag(tplA, board);

  assert.equal(drake.dragging, false, 'gesture ended at mouseup');
  assert.equal(pendings.length, 1);
  var op1 = pendings[0].args[4];
  assert.equal(op1.state, 'pending');
  var placeholder1 = pendings[0].args[0];

  // Left templates are never consumed.
  assert.equal(templates.contains(tplA), true, 'original template stays in left panel');
  assert.equal(templates.children.length, 3, 'all templates remain');
  assert.notEqual(placeholder1, tplA, 'placeholder is the copy clone');
  assert.equal(placeholder1.textContent, 'Template A');
  assert.equal(placeholder1.classList.contains('gu-pending'), true);
  assert.equal(board.contains(placeholder1), true);

  // Mirror artifacts are removed with the gesture.
  assert.equal(env.document.querySelectorAll('.gu-mirror').length, 0);
  assert.equal(env.document.querySelectorAll('.gu-unselectable').length, 0);
  assert.equal(drops.length, 0, 'no success drop before approval');

  // --- While op1 waits, drag Template B as well -------------------------
  env.simulateDrag(tplB, board);
  assert.equal(pendings.length, 2, 'second drag starts and parks independently');
  var op2 = pendings[1].args[4];
  var placeholder2 = pendings[1].args[0];
  assert.notEqual(placeholder1, placeholder2);
  assert.equal(templates.children.length, 3, 'templates still untouched');
  assert.equal(env.document.querySelectorAll('.gu-mirror').length, 0);
  assert.equal(board.querySelectorAll('.gu-pending').length, 2);
  assert.equal(drake.getPending().length, 2);

  // Scripted completion order: op2 approved first, op1 rejected later.
  controls.get(op2.id).resolve(true);
  await env.flush();
  assert.equal(drops.length, 1);
  assert.equal(drops[0][0], placeholder2);
  assert.equal(placeholder2.classList.contains('gu-pending'), false);
  assert.equal(board.contains(placeholder2), true);

  controls.get(op1.id).resolve(false);
  await env.flush();
  assert.equal(board.contains(placeholder1), false, 'rejected clone removed');
  assert.equal(board.contains(placeholder2), true, 'approved later clone stays');
  assert.equal(templates.children.length, 3);
  assert.equal(drake.getPending().length, 0);
  drake.destroy();
});

test('option and event aliases resolve to the same pending flow', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });

  var seen = [];
  var drake = env.dragula([env.$('templates'), env.$('board')], {
    asyncAccepts: function () { return env.deferred().promise; }
  });
  drake.on('dropPending', function (el, target, source, sibling, op) {
    seen.push(op);
  });

  var a = env.$('tpl-a');
  var board = env.$('board');
  drake.start(a);
  board.appendChild(a);
  drake.end();

  assert.equal(seen.length, 1, 'alias event fired');
  assert.equal(drake.getPending().length, 1);
  assert.equal(drake.getPending()[0], seen[0], 'alias carries the same handle');
  assert.equal(seen[0].state, 'pending');
  assert.equal(a.classList.contains('gu-pending'), true);
  drake.destroy();
});

test('full pointer flow without approve: synchronous move emits drop and relocates item', async function (t) {
  var env = envHelper.createEnv();
  t.after(function () { env.close(); });
  env.installHitTesting(defaultRects(env));

  var drops = [];
  var drake = env.dragula([env.$('shelf'), env.$('board')]);
  drake.on('drop', function () { drops.push(Array.prototype.slice.call(arguments)); });

  var item = env.$('shelf-item');
  var shelf = env.$('shelf');
  var board = env.$('board');
  assert.equal(shelf.contains(item), true);

  env.simulateDrag(item, board);

  assert.equal(drops.length, 1, 'synchronous drop fired through the real event path');
  assert.equal(drops[0][0], item);
  assert.equal(drops[0][1], board);
  assert.equal(board.contains(item), true, 'item relocated by normal move mode');
  assert.equal(env.document.querySelectorAll('.gu-mirror').length, 0);
  drake.destroy();
});
