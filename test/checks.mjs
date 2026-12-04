// Checks for the notebook. Each group drives the real Go engine (via
// test/harness, which imports internal/notebook) and asserts observable
// behaviour: statuses, outputs, history, task sharing and persistence.
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';
import {Driver, goBinary, cell, taskFor, tasksFor, runFor, bucket} from './checks-lib.mjs';

const bin = goBinary();
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'notebook-checks-'));
const binDir = path.dirname(bin);

function releaseDrive(actions) {
  const d = new Driver(bin);
  actions(d);
  return d.execute();
}

function lastState(responses) {
  return responses[responses.length - 1].state;
}

/* ------------------------------------------------------------------ */
/* normal: precedence/IDs/names, stale isolation, release buckets      */
/* ------------------------------------------------------------------ */

async function normal(c) {
  // -- integer grammar, precedence, ID references, display names ---------
  {
    const r = releaseDrive(d => d
      .add('a', '1+2*3')
      .add('b', 'a*2')
      .add('neg', '-(4)+0')
      .run('b')
      .release('0'));
    const s = lastState(r);
    c.equal(cell(s, 'a').status, 'latest', 'a latest after release');
    c.equal(cell(s, 'a').output.value, 7, 'multiplication binds tighter than addition');
    c.equal(cell(s, 'b').output.value, 14, 'unit reference by ID');
    c.equal(cell(s, 'neg').status, 'idle', 'unrun cell stays idle');
  }

  // -- overflow is a failure, not wraparound ------------------------------
  {
    const r = releaseDrive(d => d
      .add('max', '2147483647+1')
      .add('ok', '3')
      .run('max')
      .release('0'));
    const s = lastState(r);
    c.equal(cell(s, 'max').status, 'failed', 'overflow marked failed');
    c.ok(/overflow/i.test(cell(s, 'max').output.error), 'overflow error text');
    c.equal(cell(s, 'ok').status, 'idle', 'sibling untouched');
  }

  // -- display names / reordering never affect meaning -------------------
  {
    const r = releaseDrive(d => d
      .add('a', '2', {name: '基数'})
      .add('b', 'a+1', {name: '合计'})
      .move('b', 0)
      .setName('a', '改过的名字')
      .run('b')
      .release('0'));
    const s = lastState(r);
    c.equal(s.order, ['b', 'a'], 'b moved to the top');
    c.equal(cell(s, 'b').output.value, 3, 'reorder/rename did not change meaning');
    c.equal(cell(s, 'a').name, '改过的名字', 'display name updated');
  }

  // -- disposal: normal case from materials/cases.json -------------------
  // The case models b's request as "b@a1" and then edits a to 5 while b is in
  // flight, finally completing the old request with 2. We model the old
  // request with a 0-delay a and a held b; the action sequence is
  // a=5 then complete:b@a1=2.
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .run('b'));
    let s = lastState(r);
    c.equal(cell(s, 'b').status, 'running', 'request is running');
    c.equal(bucket(s, '250').waiting, 1, 'b reply is waiting in the 250 bucket');
    c.equal(cell(s, 'a').output, undefined, 'nothing applied before release');

    // "a=5" while b's old request is in flight.
    const r2 = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .run('b')
      .setExpr('a', '5'));
    s = lastState(r2);
    c.equal(cell(s, 'a').version, 2, 'a version bumped');
    c.equal(cell(s, 'b').status, 'stale', 'b marked stale immediately');

    // Old b task eventually succeeds: history only, no current output.
    const r3 = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .run('b')
      .setExpr('a', '5')
      .release('0')     // a@v1 is released first
      .release('250')); // now old b@v1 succeeds
    s = lastState(r3);
    c.equal(cell(s, 'b').status, 'stale', 'old result did not overwrite the stale current output');
    c.equal(cell(s, 'b').output, undefined, 'no current output from the old run');
    const hist = cell(s, 'b').history || [];
    c.ok(hist.some(h => h.status === 'success' && h.value === 2), 'old value 2 recorded in history');
    c.equal(cell(s, 'a').status, 'stale', 'a is stale until re-run');
    // No new-version downstream run was triggered by the late success.
    c.equal((s.runs || []).filter(x => x.target === 'b' && x.active).length, 0, 'late success started no new downstream run');
  }

  // -- a late reply from a superseded run is also recorded for the edited
  //    upstream itself, and the edit's old output is never current ----------
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '250'})
      .run('a')
      .setExpr('a', '5')
      .release('250'));
    const s = lastState(r);
    c.equal(cell(s, 'a').status, 'stale', 'edited upstream stays stale');
    const hist = cell(s, 'a').history || [];
    c.ok(hist.some(h => h.status === 'success' && h.value === 1), 'old a value only in history');
    c.equal(cell(s, 'a').output, undefined, 'old a output not current');
    // The superseded request is still listed so it can be cancelled/removed.
    const runs = s.runs || [];
    c.ok(runs.some(x => x.target === 'a' && x.obsolete), 'superseded request listed');
    c.ok(!runs.some(x => x.target === 'a' && x.active), 'superseded request no longer active');
  }

  // -- current-version run after the edit gives the new value -------------
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '0'})
      .run('b')
      .setExpr('a', '5')
      .run('b')
      .release('0'));
    const s = lastState(r);
    c.equal(cell(s, 'a').output.value, 5, 'new a value');
    c.equal(cell(s, 'b').output.value, 6, 'new b value from the new closure');
    c.equal(cell(s, 'b').status, 'latest', 'b latest again');
  }
}

/* ------------------------------------------------------------------ */
/* counterexample: cycles reported before execution, no tasks created  */
/* ------------------------------------------------------------------ */

async function counterexample(c) {
  // Two-node cycle from cases.json.
  const r = releaseDrive(d => d
    .add('a', 'b+1')
    .add('b', 'a+1')
    .run('a'));
  const runResp = r.find(x => x.op === 'run');
  c.ok(runResp.ok === false, 'run rejected');
  c.equal(runResp.error.kind, 'cycle', 'rejection is a cycle');
  c.equal(runResp.error.cycle, ['a', 'b', 'a'], 'cycle path drawn a→b→a');
  const s = lastState(r);
  c.equal((s.tasks || []).length, 0, 'no computation tasks were created');
  c.equal((s.runs || []).length, 0, 'no request was registered');

  // Self-reference: a = a+1.
  {
    const r2 = releaseDrive(d => d.add('a', '1').setExpr('a', 'a+1').run('a'));
    const rr = r2.find(x => x.op === 'run');
    c.equal(rr.error.kind, 'cycle', 'self-reference rejected');
    c.equal(rr.error.cycle, ['a', 'a'], 'self cycle drawn');
  }

  // A 3-node cycle through a target that is itself fine must still be
  // detected from the closure, not just the target.
  {
    const r3 = releaseDrive(d => d
      .add('top', 'mid+1')
      .add('mid', 'base*2')
      .add('base', 'top-3')
      .run('top'));
    const rr = r3.find(x => x.op === 'run');
    c.equal(rr.error.kind, 'cycle', 'transitive cycle rejected');
    const cyc = rr.error.cycle;
    c.equal(cyc[0], 'top', 'cycle starts at the repeated node');
    c.equal(cyc[cyc.length - 1], 'top', 'cycle closes at the repeated node');
    c.ok(cyc.includes('mid') && cyc.includes('base'), 'full cycle path listed');
    c.equal((lastState(r3).tasks || []).length, 0, 'no tasks for the 3-node cycle');
  }

  // A cycle only among downstream cells must not block an unrelated run.
  {
    const r4 = releaseDrive(d => d
      .add('x', 'y+1')
      .add('y', 'x+1')
      .add('safe', '2*3')
      .run('safe')
      .release('0'));
    const s4 = lastState(r4);
    c.equal(cell(s4, 'safe').status, 'latest', 'unrelated expression still runs');
    c.equal(cell(s4, 'safe').output.value, 6, 'unrelated value correct');
    c.equal((s4.tasks || []).length, 1, 'only the safe task was created');
  }
}

/* ------------------------------------------------------------------ */
/* recovery: shared dependency survives one cancel, dies with the last */
/* ------------------------------------------------------------------ */

async function recovery(c) {
  // b and c both need a. Cancel b: a must keep serving c.
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .add('c', 'a+2', {delay: '800'})
      .run('b')
      .run('c')
      .cancel('b'));
    const resp = r.find(x => x.op === 'cancel');
    c.equal(resp.cancel.cancelled, true, 'b request cancelled');
    let s = resp.state;
    const shared = taskFor(s, 'a');
    c.equal(shared.state, 'ready', 'shared a still alive (ready) after b cancels');
    c.equal(shared.userRuns, ['r2'], 'a now used only by c');
    c.equal(taskFor(s, 'b').state, 'cancelled', 'unshared b task stopped');
    c.equal(cell(s, 'c').status, 'running', 'c keeps waiting for a');

    // Releasing the 0 bucket delivers a for c; c stays held in 800.
    const r2 = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .add('c', 'a+2', {delay: '800'})
      .run('b')
      .run('c')
      .cancel('b')
      .release('0'));
    s = lastState(r2);
    c.equal(bucket(s, '0').ready, 0, 'a delivered for the surviving user');
    c.equal(bucket(s, '800').ready, 1, 'c is ready but still held in its bucket');
    c.equal(cell(s, 'c').status, 'running', 'c is still running');

    const r3 = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .add('c', 'a+2', {delay: '800'})
      .run('b')
      .run('c')
      .cancel('b')
      .release('0')
      .release('800'));
    s = lastState(r3);
    c.equal(cell(s, 'c').output.value, 3, 'c completes using the shared a');
    c.equal(cell(s, 'c').status, 'latest', 'c latest');
  }

  // Last user cancels → shared computation stops.
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .add('c', 'a+2', {delay: '800'})
      .run('b')
      .run('c')
      .cancel('b')
      .cancel('c'));
    const s = lastState(r);
    c.equal(taskFor(s, 'a').state, 'cancelled', 'a stopped after the last user cancelled');
    c.equal(taskFor(s, 'c').state, 'cancelled', 'c stopped');
    c.equal(cell(s, 'c').status, 'idle', 'c has no fake running state');
  }

  // Cancel an superseded (obsolete) request: it must not leave a stuck
  // "running" badge, and the last-user rule still stops shared tasks.
  {
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '800'})
      .run('b')
      .setExpr('a', '5')
      .cancel('b'));
    const s = lastState(r);
    c.equal(cell(s, 'b').status, 'stale', 'b stale after cancelling its superseded request');
    const t = taskFor(s, 'b');
    c.equal(t.state, 'cancelled', 'b computation stopped');
    c.ok((cell(s, 'b').history || []).some(h => h.status === 'cancelled'), 'cancellation recorded in history');
  }

  // Save/reopen: expressions and history survive; live running state does not.
  {
    const savePath = path.join(tmp, 'notebook.json');
    const r = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '250'})
      .run('b')
      .save(savePath));
    const s = lastState(r);
    c.equal(cell(s, 'b').status, 'running', 'before save b is running');
    c.ok(fs.existsSync(savePath), 'save file written');

    const r2 = releaseDrive(d => d.load(savePath));
    const s2 = lastState(r2);
    c.equal(cell(s2, 'a').expr, '1', 'expression a preserved');
    c.equal(cell(s2, 'b').expr, 'a+1', 'expression b preserved');
    c.equal(cell(s2, 'b').status, 'idle', 'running status not restored (no fake state)');
    c.equal((s2.tasks || []).length, 0, 'no tasks restored');
    c.equal((s2.runs || []).length, 0, 'no live runs restored');

    // History survives even for a completed run.
    const savePath2 = path.join(tmp, 'notebook2.json');
    const r3 = releaseDrive(d => d
      .add('a', '1', {delay: '0'})
      .add('b', 'a+1', {delay: '0'})
      .run('b')
      .release('0')
      .save(savePath2));
    const s3 = lastState(r3);
    c.ok((cell(s3, 'b').history || []).length >= 1, 'history exists before save');
    const r4 = releaseDrive(d => d.load(savePath2));
    const s4 = lastState(r4);
    c.equal(cell(s4, 'b').expr, 'a+1', 'expression survives reopen');
    c.ok((cell(s4, 'b').history || []).length >= 1, 'history survives reopen');
    // A reloaded notebook can be run again from scratch.
    const r5 = releaseDrive(d => d.load(savePath2).run('b').release('0'));
    const s5 = lastState(r5);
    c.equal(cell(s5, 'b').output.value, 2, 'reloaded notebook computes fresh');
  }
}

export const checks = [
  {name: 'normal', run: normal},
  {name: 'counterexample', run: counterexample},
  {name: 'recovery', run: recovery},
];
