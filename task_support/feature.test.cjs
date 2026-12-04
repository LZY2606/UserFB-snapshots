'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const vm = require('node:vm');

const {Blockly, javascriptGenerator} = require('./load-source.cjs');

// Events are dispatched on a short timer; flush so undo/redo stacks and the
// workspace change listeners have processed the real events.
const flush = (ms = 30) => new Promise((resolve) => setTimeout(resolve, ms));

function makeLet(ws, name, id) {
  const block = ws.newBlock('variables_let', id);
  if (name !== undefined && name !== null) {
    block.setFieldValue(name, 'VAR');
  }
  return block;
}

const letModel = (letBlock) => letBlock.getVarModels()[0];

function makeGet(ws, variableId) {
  const block = ws.newBlock('variables_get');
  block.setFieldValue(variableId, 'VAR');
  return block;
}

function makeSet(ws, variableId) {
  const block = ws.newBlock('variables_set');
  block.setFieldValue(variableId, 'VAR');
  return block;
}

function makeNumber(ws, value) {
  const block = ws.newBlock('math_number');
  block.setFieldValue(value, 'NUM');
  return block;
}

/** Invokes the real FieldVariable dropdown generator and returns id -> label. */
function menuLabels(field) {
  const options = Blockly.FieldVariable.dropdownCreate.call(field);
  const labels = new Map();
  for (const option of options) {
    const [label, value] = option;
    if (
      value === Blockly.RENAME_VARIABLE_ID ||
      value === Blockly.DELETE_VARIABLE_ID
    ) {
      continue;
    }
    labels.set(value, label);
  }
  return labels;
}

function scopeErrors(ws) {
  return Blockly.Variables.getScopeErrors(ws);
}

function runGenerated(ws) {
  const code = javascriptGenerator.workspaceToCode(ws);
  const context = {};
  vm.runInNewContext(code, context);
  return {code, context};
}

test('variables_let owns an independent scoped model; unscoped APIs stay global-only', () => {
  const ws = new Blockly.Workspace();
  const map = ws.getVariableMap();

  const globalX = map.createVariable('x', '', 'global-x-id');
  assert.equal(globalX.getScopeId(), null);

  const outer = makeLet(ws, 'x');
  const outerModel = letModel(outer);
  assert.notEqual(outerModel.getId(), globalX.getId());
  assert.equal(outerModel.getScopeId(), outer.id);

  const parallel = makeLet(ws, 'x');
  const parallelModel = letModel(parallel);
  assert.notEqual(parallelModel.getId(), outerModel.getId());
  assert.equal(parallelModel.getScopeId(), parallel.id);
  assert.notEqual(parallelModel.getScopeId(), outerModel.getScopeId());

  // Unscoped create/get by name continue to operate on globals only: the
  // same-named locals neither merge nor conflict.
  assert.equal(map.createVariable('x').getId(), 'global-x-id');
  assert.throws(
    () => map.createVariable('x', '', 'a-different-id'),
    /conflicts/,
  );
  assert.equal(map.getVariable('x').getId(), 'global-x-id');
  assert.equal(map.getVariable('x', '').getId(), 'global-x-id');

  // Editing VAR changes only the display name; the variable ID and scope stay.
  outer.setFieldValue('renamed', 'VAR');
  assert.equal(outerModel.getName(), 'renamed');
  assert.equal(letModel(outer).getId(), outerModel.getId());
  assert.equal(outerModel.getScopeId(), outer.id);
  assert.equal(map.getVariable('renamed'), null);
  assert.equal(map.getVariableById(outerModel.getId()).getScopeId(), outer.id);

  // The requested public surface exists.
  assert.equal(typeof Blockly.Blocks.variables_let.init, 'function');
  assert.equal(typeof Blockly.Variables.getScopeErrors, 'function');
  assert.equal(
    Blockly.Variables.LOCAL_OUT_OF_SCOPE_CODE,
    'BLOCKLY_LOCAL_OUT_OF_SCOPE',
  );

  ws.dispose();
});

test('visibility follows the real DO/VALUE/NEXT edges and keeps ID bindings', () => {
  // ---- Case A: nested same-name locals, every reference in its proper DO.
  const ws = new Blockly.Workspace();
  const map = ws.getVariableMap();
  const globalX = map.createVariable('x', '', 'global-x');
  const probe = map.createVariable('p', '', 'probe-id');

  const l1 = makeLet(ws, 'x', 'let-outer');
  const m1 = letModel(l1);
  l1.getInput('VALUE').connection.connect(makeNumber(ws, 1).outputConnection);

  const l2 = makeLet(ws, 'x', 'let-inner');
  const m2 = letModel(l2);
  l2.getInput('VALUE').connection.connect(makeNumber(ws, 2).outputConnection);
  l1.getInput('DO').connection.connect(l2.previousConnection);

  // Inside inner DO: change inner x by 1, then set probe to inner x.
  const changeInner = ws.newBlock('math_change');
  changeInner.setFieldValue(m2.getId(), 'VAR');
  changeInner.getInput('DELTA').connection.connect(
    makeNumber(ws, 1).outputConnection,
  );
  const setInnerProbe = makeSet(ws, probe.getId());
  const getInnerX = makeGet(ws, m2.getId());
  setInnerProbe.getInput('VALUE').connection.connect(getInnerX.outputConnection);
  l2.getInput('DO').connection.connect(changeInner.previousConnection);
  changeInner.nextConnection.connect(setInnerProbe.previousConnection);

  // After the inner declaration but still in outer DO: read outer x.
  const setOuterProbe = makeSet(ws, probe.getId());
  const getOuterX = makeGet(ws, m1.getId());
  setOuterProbe.getInput('VALUE').connection.connect(getOuterX.outputConnection);
  l2.nextConnection.connect(setOuterProbe.previousConnection);

  assert.deepEqual(scopeErrors(ws), []);

  // Dropdown of the inner getter lists all three x identities with
  // distinguishable origins, keyed by variable ID.
  const innerMenu = menuLabels(getInnerX.getField('VAR'));
  assert.equal(innerMenu.get(globalX.getId()), 'x (global)');
  assert.ok(innerMenu.has(m1.getId()));
  assert.ok(innerMenu.has(m2.getId()));
  assert.notEqual(innerMenu.get(m1.getId()), innerMenu.get(m2.getId()));
  assert.match(innerMenu.get(m1.getId()), /local let-ou/);
  assert.match(innerMenu.get(m2.getId()), /local let-in/);

  // The outer getter sits in the outer DO chain AFTER the inner let's NEXT
  // edge, so the inner local is not visible there (edge-by-edge judgment).
  const outerMenu = menuLabels(getOuterX.getField('VAR'));
  assert.ok(outerMenu.has(m1.getId()));
  assert.ok(outerMenu.has(globalX.getId()));
  assert.equal(outerMenu.has(m2.getId()), false);
  assert.equal(getOuterX.getField('VAR').getValue(), m1.getId());
  assert.equal(outerMenu.get(m1.getId()), 'x (local let-oute)');

  // ---- Case B: own VALUE is outer scope; NEXT is outside the scope.
  const wsB = new Blockly.Workspace();
  const l0 = makeLet(wsB, 'y', 'let-y');
  const m0 = letModel(l0);
  l0.getInput('VALUE').connection.connect(makeNumber(wsB, 5).outputConnection);

  const lXB = makeLet(wsB, 'x', 'let-x-outer-value');
  const mXB = letModel(lXB);
  // lXB's VALUE reads the enclosing l0 local: valid because lXB itself is in
  // l0's DO and the walk reaches l0 through its DO edge.
  const getOuterYInValue = makeGet(wsB, m0.getId());
  lXB.getInput('VALUE').connection.connect(getOuterYInValue.outputConnection);
  l0.getInput('DO').connection.connect(lXB.previousConnection);
  assert.deepEqual(scopeErrors(wsB), []);

  // A local referenced from its OWN VALUE is out of scope.
  const lSelf = makeLet(wsB, 'z', 'let-self');
  const mSelf = letModel(lSelf);
  const getSelf = makeGet(wsB, mSelf.getId());
  lSelf.getInput('VALUE').connection.connect(getSelf.outputConnection);

  // A reference chained on the declaration's NEXT connection is out of scope.
  const setNext = makeSet(wsB, m0.getId());
  setNext.getInput('VALUE').connection.connect(makeNumber(wsB, 9).outputConnection);
  l0.nextConnection.connect(setNext.previousConnection);

  const errorsB = scopeErrors(wsB);
  assert.equal(errorsB.length, 2);
  assert.ok(
    errorsB.some(
      (e) =>
        e.blockId === getSelf.id &&
        e.variableId === mSelf.getId() &&
        e.scopeId === lSelf.id,
    ),
  );
  assert.ok(
    errorsB.some(
      (e) =>
        e.blockId === setNext.id &&
        e.variableId === m0.getId() &&
        e.scopeId === l0.id,
    ),
  );

  // ---- Case C: a closer same-named declaration never rebinds an old ref.
  const wsC = new Blockly.Workspace();
  const lOuter = makeLet(wsC, 'x', 'let-c-outer');
  const mOuterC = letModel(lOuter);
  const holder = makeSet(wsC, mOuterC.getId());
  holder.getInput('VALUE').connection.connect(makeNumber(wsC, 7).outputConnection);
  lOuter.getInput('DO').connection.connect(holder.previousConnection);
  assert.deepEqual(scopeErrors(wsC), []);

  const lInnerC = makeLet(wsC, 'x', 'let-c-inner');
  const mInnerC = letModel(lInnerC);
  // Insert the new same-named declaration between lOuter's DO and holder.
  lOuter.getInput('DO').connection.disconnect();
  lOuter.getInput('DO').connection.connect(lInnerC.previousConnection);
  lInnerC.getInput('DO').connection.connect(holder.previousConnection);

  assert.equal(holder.getFieldValue('VAR'), mOuterC.getId());
  assert.deepEqual(scopeErrors(wsC), []);
  const holderMenu = menuLabels(holder.getField('VAR'));
  assert.ok(holderMenu.has(mOuterC.getId()));
  assert.ok(holderMenu.has(mInnerC.getId()));
  assert.equal(holder.getField('VAR').getValue(), mOuterC.getId());

  ws.dispose();
  wsB.dispose();
  wsC.dispose();
});

test('JavaScript generation follows the same bindings and throws for dangling refs', () => {
  // Default VALUE is 0 and an unconnected VALUE still yields a valid program.
  const wsDefault = new Blockly.Workspace();
  const probeDefault = wsDefault.getVariableMap().createVariable('pd', '', 'pd');
  const lDefault = makeLet(wsDefault, 'd');
  const mDefault = letModel(lDefault);
  const setDefault = makeSet(wsDefault, probeDefault.getId());
  setDefault.getInput('VALUE').connection.connect(
    makeGet(wsDefault, mDefault.getId()).outputConnection,
  );
  lDefault.getInput('DO').connection.connect(setDefault.previousConnection);
  const defaultRun = runGenerated(wsDefault);
  assert.match(defaultRun.code, /let\s+\w+\s*=\s*0;/);
  assert.equal(defaultRun.context.pd, 0);

  // Non-empty VALUE is evaluated exactly once as the initializer.
  const wsOnce = new Blockly.Workspace();
  const probeOnce = wsOnce.getVariableMap().createVariable('po', '', 'po');
  const lOnce = makeLet(wsOnce, 'z');
  const mOnce = letModel(lOnce);
  lOnce.getInput('VALUE').connection.connect(makeNumber(wsOnce, 42).outputConnection);
  const setOnce = makeSet(wsOnce, probeOnce.getId());
  setOnce.getInput('VALUE').connection.connect(
    makeGet(wsOnce, mOnce.getId()).outputConnection,
  );
  lOnce.getInput('DO').connection.connect(setOnce.previousConnection);
  const onceRun = runGenerated(wsOnce);
  assert.ok(onceRun.code.includes('let z = 42;'));
  assert.equal((onceRun.code.match(/= 42;/g) || []).length, 1);
  assert.equal(onceRun.context.po, 42);

  // Nested same-name locals + explicit global/outer selections execute with
  // no capture, and math_change binds to the selected local ID.
  const ws = new Blockly.Workspace();
  const map = ws.getVariableMap();
  const gInner = map.createVariable('pi', '', 'g-pi');
  const gOuter = map.createVariable('po', '', 'g-po');
  const gGlobal = map.createVariable('pg', '', 'g-pg');
  const globalX = map.createVariable('x', '', 'g-x');

  const setGlobalX = makeSet(ws, globalX.getId());
  setGlobalX.getInput('VALUE').connection.connect(makeNumber(ws, 3).outputConnection);

  const l1 = makeLet(ws, 'x', 'gen-outer');
  const m1 = letModel(l1);
  l1.getInput('VALUE').connection.connect(makeNumber(ws, 1).outputConnection);
  setGlobalX.nextConnection.connect(l1.previousConnection);

  const l2 = makeLet(ws, 'x', 'gen-inner');
  const m2 = letModel(l2);
  l2.getInput('VALUE').connection.connect(makeNumber(ws, 2).outputConnection);
  l1.getInput('DO').connection.connect(l2.previousConnection);

  const changeInner = ws.newBlock('math_change');
  changeInner.setFieldValue(m2.getId(), 'VAR');
  changeInner.getInput('DELTA').connection.connect(makeNumber(ws, 1).outputConnection);
  const setInner = makeSet(ws, gInner.getId());
  setInner.getInput('VALUE').connection.connect(makeGet(ws, m2.getId()).outputConnection);
  l2.getInput('DO').connection.connect(changeInner.previousConnection);
  changeInner.nextConnection.connect(setInner.previousConnection);

  const setOuter = makeSet(ws, gOuter.getId());
  setOuter.getInput('VALUE').connection.connect(makeGet(ws, m1.getId()).outputConnection);
  l2.nextConnection.connect(setOuter.previousConnection);

  const setGlobalProbe = makeSet(ws, gGlobal.getId());
  setGlobalProbe.getInput('VALUE').connection.connect(makeGet(ws, globalX.getId()).outputConnection);
  l1.nextConnection.connect(setGlobalProbe.previousConnection);

  const run = runGenerated(ws);
  assert.equal(run.context.pi, 3); // inner x: 2 + math_change 1
  assert.equal(run.context.po, 1); // outer local x
  assert.equal(run.context.pg, 3); // global x after the let's NEXT edge

  // Locals get per-ID generated names and are absent from the global var line.
  javascriptGenerator.init(ws);
  const name1 = javascriptGenerator.scopeVariableNames_.get(m1.getId());
  const name2 = javascriptGenerator.scopeVariableNames_.get(m2.getId());
  assert.ok(name1 && name2 && name1 !== name2 && name1 !== 'x' && name2 !== 'x');
  const globalVarLine = run.code.split('\n').find((line) => line.startsWith('var '));
  assert.ok(globalVarLine);
  assert.ok(globalVarLine.includes('x'));
  assert.ok(!globalVarLine.includes(name1));
  assert.ok(!globalVarLine.includes(name2));

  // A dangling local reference makes workspaceToCode throw the contract error.
  const wsBad = new Blockly.Workspace();
  const lBad = makeLet(wsBad, 'x');
  const mBad = letModel(lBad);
  const dangling = makeGet(wsBad, mBad.getId()); // top-level, not in DO
  assert.throws(
    () => javascriptGenerator.workspaceToCode(wsBad),
    (error) =>
      error.code === 'BLOCKLY_LOCAL_OUT_OF_SCOPE' &&
      error.blockId === dangling.id &&
      error.variableId === mBad.getId(),
  );

  wsDefault.dispose();
  wsOnce.dispose();
  ws.dispose();
  wsBad.dispose();
});

test('dragging a reference out of DO marks it unavailable and reconnect/undo restores it', async () => {
  const ws = new Blockly.Workspace();
  const l = makeLet(ws, 'x', 'drag-let');
  const m = letModel(l);
  const holder = makeSet(ws, m.getId());
  holder.getInput('VALUE').connection.connect(makeNumber(ws, 5).outputConnection);
  l.getInput('DO').connection.connect(holder.previousConnection);
  assert.deepEqual(scopeErrors(ws), []);
  await flush();

  // Simulate dragging the statement stack out of the DO input via the real
  // connection API (same edges the dragger manipulates).
  l.getInput('DO').connection.disconnect();
  await flush();

  assert.ok(ws.getBlockById(holder.id));
  assert.equal(holder.getFieldValue('VAR'), m.getId());
  assert.equal(holder.getField('VAR').getText(), 'x');
  assert.deepEqual(scopeErrors(ws), [
    {blockId: holder.id, variableId: m.getId(), scopeId: l.id},
  ]);

  // Reconnect through the real connection: state recovers from structure.
  l.getInput('DO').connection.connect(holder.previousConnection);
  assert.deepEqual(scopeErrors(ws), []);
  await flush();

  // Undo the connection change -> disconnected/unavailable again.
  ws.undo();
  await flush();
  assert.equal(scopeErrors(ws).length, 1);
  assert.equal(scopeErrors(ws)[0].blockId, holder.id);

  // Redo the connection -> available again.
  ws.redo();
  await flush();
  assert.deepEqual(scopeErrors(ws), []);

  ws.dispose();
});

test('declaration deletion undo restores block and variable IDs; dangling refs survive JSON reload', async () => {
  // ---- Part 1: deleting the whole declaration stack and undoing restores IDs.
  const wsA = new Blockly.Workspace();
  const lA = makeLet(wsA, 'x', 'delete-let');
  const mA = letModel(lA);
  const holderA = makeSet(wsA, mA.getId());
  holderA.getInput('VALUE').connection.connect(makeNumber(wsA, 9).outputConnection);
  lA.getInput('DO').connection.connect(holderA.previousConnection);
  await flush();

  lA.dispose();
  await flush();
  assert.equal(wsA.getBlockById(lA.id), null);
  assert.equal(wsA.getBlockById(holderA.id), null);
  // The local model is retained so an undo can restore the exact identity.
  const retained = wsA.getVariableMap().getVariableById(mA.getId());
  assert.ok(retained);
  assert.equal(retained.getScopeId(), lA.id);

  wsA.undo();
  await flush();
  const restoredLet = wsA.getBlockById(lA.id);
  assert.ok(restoredLet);
  assert.equal(restoredLet.id, lA.id);
  const restoredModel = restoredLet.getVarModels()[0];
  assert.equal(restoredModel.getId(), mA.getId());
  assert.equal(restoredModel.getScopeId(), lA.id);
  const restoredHolder = wsA.getBlockById(holderA.id);
  assert.ok(restoredHolder);
  assert.equal(restoredHolder.getFieldValue('VAR'), mA.getId());
  assert.deepEqual(scopeErrors(wsA), []);

  wsA.redo();
  await flush();
  assert.equal(wsA.getBlockById(lA.id), null);
  wsA.dispose();

  // ---- Part 2: a reference left outside the deleted declaration survives
  //      workspace JSON save/load and stays unavailable (no global fallback).
  const wsB = new Blockly.Workspace();
  const lB = makeLet(wsB, 'x', 'orphan-let');
  const mB = letModel(lB);
  const ref = makeSet(wsB, mB.getId());
  ref.getInput('VALUE').connection.connect(makeNumber(wsB, 1).outputConnection);
  // Move the reference into DO then drag it back out, as in the editor.
  lB.getInput('DO').connection.connect(ref.previousConnection);
  lB.getInput('DO').connection.disconnect();
  await flush();

  lB.dispose();
  await flush();
  assert.ok(wsB.getBlockById(ref.id));
  assert.equal(ref.getFieldValue('VAR'), mB.getId());
  assert.equal(ref.getField('VAR').getText(), 'x');
  assert.deepEqual(scopeErrors(wsB), [
    {blockId: ref.id, variableId: mB.getId(), scopeId: lB.id},
  ]);

  const state = Blockly.serialization.workspaces.save(wsB);
  assert.ok(
    state.variables.some(
      (v) => v.id === mB.getId() && v.scopeId === lB.id && v.name === 'x',
    ),
  );

  const wsC = new Blockly.Workspace();
  Blockly.serialization.workspaces.load(state, wsC);
  await flush();

  const reloadedRef = wsC.getBlockById(ref.id);
  assert.ok(reloadedRef);
  assert.equal(reloadedRef.getFieldValue('VAR'), mB.getId());
  assert.equal(reloadedRef.getField('VAR').getText(), 'x');

  const reloadedModel = wsC.getVariableMap().getVariableById(mB.getId());
  assert.ok(reloadedModel);
  assert.equal(reloadedModel.getScopeId(), lB.id);
  // Unscoped name lookup must not have manufactured/merged a global 'x'.
  assert.equal(wsC.getVariableMap().getVariable('x'), null);

  const reloadedErrors = scopeErrors(wsC);
  assert.ok(
    reloadedErrors.some(
      (e) =>
        e.blockId === ref.id &&
        e.variableId === mB.getId() &&
        e.scopeId === lB.id,
    ),
  );

  assert.throws(
    () => javascriptGenerator.workspaceToCode(wsC),
    (error) =>
      error.code === 'BLOCKLY_LOCAL_OUT_OF_SCOPE' &&
      error.blockId === ref.id &&
      error.variableId === mB.getId(),
  );

  wsB.dispose();
  wsC.dispose();
});
