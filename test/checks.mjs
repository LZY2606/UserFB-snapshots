// Application checks for the borrow-graph checker.
//
// Run with `node task_support/run-checks.mjs`. The runner imports this file
// and expects exactly the groups normal, counterexample and recovery, each
// exercising the real implementation (the Go CLI) through child processes.
//
// The Go binary is built on demand into .build/ so `node task_support/
// run-checks.mjs` works from a clean checkout.

import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const ROOT = process.cwd();
const BIN = path.join(ROOT, '.build', 'borrow-cli');

function buildOnce() {
  if (fs.existsSync(BIN)) return;
  fs.mkdirSync(path.dirname(BIN), {recursive: true});
  const r = spawnSync('go', ['build', '-o', path.relative(ROOT, BIN), './cmd/cli'], {
    cwd: ROOT,
    encoding: 'utf8',
    timeout: 120000,
  });
  if (r.status !== 0) {
    throw new Error(`go build failed: ${r.stderr || r.stdout}`);
  }
  if (!fs.existsSync(BIN)) throw new Error('go build produced no binary');
}

buildOnce();

function run(sub, payload) {
  const r = spawnSync(BIN, [sub], {
    input: JSON.stringify(payload),
    encoding: 'utf8',
    timeout: 30000,
  });
  if (r.error) throw r.error;
  if (r.status !== 0) {
    throw new Error(`${sub} failed (${r.status}): ${r.stderr || r.stdout}`);
  }
  return JSON.parse(r.stdout);
}

const check = (payload) => run('check', payload);
const trace = (payload) => run('trace', payload);

function bindingIn(step, name) {
  return (step.state.bindings || []).find((b) => b.name === name);
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      // Multiple shared refs coexist; the owner stays readable; a shared
      // ref is read-only; after end the name may be rebound.
      const program = {
        program: [
          'own A',
          'shared A as r',
          'shared A as s',
          'read r',
          'read A',
          'read s',
          'end r',
          'shared A as r',
          'read r',
        ],
      };
      const res = check(program);
      c.equal(res.legal, true, 'shared borrows coexist and the owner is readable');
      c.equal(res.checkedAssignments, 1, 'no flags means exactly one assignment');
      c.equal(res.diagnostics.length, 0, 'no diagnostics for the normal program');
      c.ok(res.programHash.length === 64, 'program hash is a sha256 hex digest');

      const tr = trace({...program, values: {}});
      c.equal(tr.legal, true, 'trace of the normal program is legal');
      const s = bindingIn(tr.steps[3], 's');
      c.equal(s.kind, 'shared', 's is a shared ref');
      c.equal(s.parent, 'A', 's descends from owner A');
      c.equal(bindingIn(tr.steps[3], 'r').frozen, false, 'shared refs are never frozen');

      // Writing through a shared ref is illegal, and an illegal instruction
      // does not change state: the later read is still legal.
      const shared = check({program: ['own A', 'shared A as r', 'write r', 'read r', 'end r']});
      c.equal(shared.legal, false, 'write through a shared ref is illegal');
      c.equal(shared.diagnostics.length, 1, 'exactly one violation position');
      c.equal(shared.diagnostics[0].line, 2, 'violation is at write r');
      c.equal(shared.diagnostics[0].code, 'SHARED-WRITE', 'shared-write diagnostic code');
      c.equal(shared.diagnostics[0].chain.join(' -> '), 'A -> r', 'borrow chain reported');
      c.equal(shared.diagnostics[0].verified, true, 'witness independently replayed');
      c.equal(shared.diagnostics[0].witness.display, '任意取值', 'flag-free witness is unconditional');
      c.equal(shared.assignments[0].violations.length, 1, 'the only path reports one violation');

      const str = trace({program: ['own A', 'shared A as r', 'write r', 'read r', 'end r'], values: {}});
      c.equal(str.legal, false, 'trace reports the illegal path');
      c.equal(str.steps[2].action, 'violation', 'write r recorded as violation');
      c.equal(str.steps[3].action, 'ok', 'read r after the violation is still legal');
      c.ok(str.steps.length === 5, 'every instruction is represented as a step');

      // Rebinding a freed name is allowed; rebinding a live name is not.
      c.equal(check({program: ['own A', 'shared A as r', 'end r', 'own r']}).legal, true,
        'ended ref name may be rebound as owner');
      c.equal(check({program: ['own A', 'shared A as r', 'shared A as r']}).legal, false,
        'live name cannot be overwritten');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      // Reborrow freeze: the exclusive parent is frozen while it has a live
      // child and becomes writable again only after end c.
      const program = {
        program: ['own A', 'mut A as p', 'mut p as c', 'write p', 'end c', 'write p'],
      };
      const res = check(program);
      c.equal(res.legal, false, 'the counterexample is illegal');
      c.equal(res.diagnostics.length, 1, 'one violation position');
      const d = res.diagnostics[0];
      c.equal(d.line, 3, 'write p while frozen is the fourth instruction');
      c.equal(d.text, 'write p', 'diagnostic names the instruction');
      c.equal(d.code, 'FROZEN', 'freeze diagnostic code');
      c.equal(d.verified, true, 'independent replay reproduces the violation');
      c.equal(d.chain.join(' -> '), 'A -> p -> c', 'borrow chain owner -> parent -> child');
      c.equal(d.witness.display, '任意取值', 'freeze happens without any flag');
      c.equal(d.occurrences, 1, 'violation occurs once');
      c.equal(res.assignments.length, 1, 'single concrete path');

      const tr = trace({...program, values: {}});
      c.equal(tr.legal, false, 'trace reports the path illegal');
      c.equal(bindingIn(tr.steps[2], 'p').frozen, true, 'p is frozen after mut p as c');
      c.equal(bindingIn(tr.steps[2], 'c').frozen, false, 'child c is not frozen');
      c.equal(tr.steps[3].action, 'violation', 'write p while frozen is a violation');
      c.equal(bindingIn(tr.steps[5], 'p').frozen, false, 'p is restored after end c');
      c.equal(tr.steps[5].action, 'ok', 'write p succeeds after end c');
      c.equal(tr.steps[5].state.bindings.length, 2, 'only owner A and p remain');

      // End rules.
      c.equal(check({program: ['own A', 'mut A as p', 'mut p as c', 'end p']}).diagnostics[0].code,
        'END-CHILDREN', 'cannot end a parent with a live child');
      c.equal(check({program: ['own A', 'end A']}).diagnostics[0].code,
        'END-OWNER', 'owners cannot be ended');
      c.equal(check({program: ['own A', 'shared A as r', 'end r', 'end r']}).diagnostics[0].code,
        'UNBOUND', 'ended ref is no longer usable');

      // Exclusive root excludes other root borrows.
      c.equal(check({program: ['own A', 'mut A as p', 'shared A as s']}).legal, false,
        'shared root borrow next to an exclusive root is illegal');
      c.equal(check({program: ['own A', 'shared A as s', 'mut A as p']}).legal, false,
        'exclusive root borrow next to a shared root is illegal');
      c.equal(check({program: ['own A', 'mut A as p', 'mut A as q']}).legal, false,
        'two exclusive root borrows are illegal');
      c.equal(check({program: ['own A', 'mut A as p', 'read A']}).legal, false,
        'owner cannot be read while an exclusive root borrow is active');

      // Ownership transfer.
      const movedBorrowed = check({program: ['own A', 'shared A as r', 'move A as B']});
      c.equal(movedBorrowed.legal, false, 'cannot move owner while borrowed');
      c.equal(movedBorrowed.diagnostics[0].code, 'BORROWED', 'move-borrowed code');
      c.equal(check({program: ['own A', 'move A as B', 'read A']}).legal, false,
        'old name is unbound after move');
      const moved = check({program: ['own A', 'move A as B', 'shared B as r', 'read B']});
      c.equal(moved.legal, true, 'move transfers the owner binding to the new name');
      c.equal(check({program: ['own A', 'own B', 'move A as B']}).diagnostics[0].code,
        'NAME-BUSY', 'move destination must be unbound');
      c.equal(check({program: ['own A', 'mut A as r', 'move r as s']}).diagnostics[0].code,
        'MOVE-NONOWNER', 'only owners can be moved');

      // Independent replay agrees on line and diagnostic code.
      for (const diag of res.diagnostics) {
        const rep = run('replay', {...program, values: diag.witness.values, expectLine: diag.line});
        c.equal(rep.matchesExpected, true, 'replay reproduces the same line');
        c.equal(rep.violation.code, diag.code, 'replay reproduces the same code');
      }
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // Two mutually exclusive branches bind the same name r to different
      // owners. Joining "r borrows A" and "r borrows B" would fabricate a
      // conflict; the per-assignment checker must not warn.
      const program = {
        flags: ['b'],
        program: [
          'own A',
          'own B',
          {if: 'b', then: ['mut A as r'], else: ['mut B as r']},
          {if: 'b', then: ['write B'], else: ['write A']},
          'end r',
        ],
      };
      const res = check(program);
      c.equal(res.legal, true, 'both assignments are legal; no bogus join warning');
      c.equal(res.checkedAssignments, 2, 'both b=false and b=true are checked');
      c.equal(res.diagnostics.length, 0, 'no cross-branch warning');
      c.equal(res.assignments.length, 2, 'two concrete paths');
      c.equal(res.assignments[0].display, 'b=false', 'false is ordered before true');
      c.equal(res.assignments[1].display, 'b=true', 'true path present');
      c.ok(res.assignments.every((a) => a.legal), 'each concrete assignment is legal');

      const f = trace({...program, values: {b: false}});
      const t = trace({...program, values: {b: true}});
      c.equal(f.legal, true, 'b=false path legal');
      c.equal(t.legal, true, 'b=true path legal');
      const takenFalse = f.steps.filter((s) => s.action === 'ok').map((s) => s.text);
      c.ok(takenFalse.includes('mut B as r'), 'b=false takes the else branch');
      c.ok(takenFalse.includes('write A'), 'b=false writes A, which is unborrowed on this path');

      // The same switch judged twice stays correlated: the write is only
      // illegal on the branch where the shared ref exists.
      const correlated = {
        flags: ['b'],
        program: [
          'own A',
          {if: 'b', then: ['mut A as r'], else: ['shared A as r']},
          'write r',
        ],
      };
      const cr = check(correlated);
      c.equal(cr.legal, false, 'write through a shared ref under b=false is illegal');
      c.equal(cr.diagnostics.length, 1, 'one diagnostic position');
      c.equal(cr.diagnostics[0].code, 'SHARED-WRITE', 'shared write code');
      c.equal(cr.assignments[0].legal, false, 'b=false is the violating path');
      c.equal(cr.assignments[1].legal, true, 'b=true is legal');
      const d = cr.diagnostics[0];
      c.equal(d.witness.display, 'b=false', 'minimal witness fixes b=false');
      c.equal(d.witness.values.b, false, 'witness replay value');
      c.equal(d.occurrences, 1, 'violation occurs on exactly one assignment');

      // Minimality under the false<true, flag-ID order: the shared branch is
      // selected by a=true alone, so b is relaxed out of the displayed
      // condition even though the violating assignments are a=true,b=false
      // and a=true,b=true.
      const twoFlags = {
        flags: ['a', 'b'],
        program: [
          'own A',
          {if: 'a', then: ['shared A as r'], else: ['mut A as r']},
          'write r',
        ],
      };
      const tf = check(twoFlags);
      c.equal(tf.legal, false, 'or-condition program has a violating assignment');
      const td = tf.diagnostics[0];
      c.equal(td.witness.display, 'a=true', 'b is relaxed; only a=true is required');
      c.equal(td.witness.values.a, true, 'required flag kept');
      c.equal(td.witness.values.b, false, 'relaxed flag defaults to false when replayed');
      c.equal(Object.keys(td.witness.condition).length, 1, 'exactly one constrained flag');
      c.equal(td.verified, true, 'relaxed witness still replays');
      c.equal(td.occurrences, 2, 'violation occurs on both assignments with a=true');
      c.equal(tf.assignments.filter((a) => !a.legal).length, 2, 'two of four assignments violate');

      // Stale witness invalidation: a hash from the old program is refused
      // after the program text changes.
      const oldHash = res.programHash;
      const edited = {...program, program: [...program.program, 'read A']};
      c.ok(check(edited).programHash !== oldHash, 'editing changes the program hash');
      const stale = run('trace', {...edited, values: {b: false}, programHash: oldHash});
      c.equal(stale.stale, true, 'old witness rejected for edited program');
      c.equal(stale.error.includes('stale'), true, 'stale error is explicit');

      // Fresh witnesses are accepted and step through freeze/restore.
      const fresh = run('trace', {...program, values: {b: false}, programHash: check(program).programHash});
      c.equal(fresh.legal, true, 'fresh witness still replays');
      c.ok(fresh.steps.length > 0, 'fresh trace has steps');

      // The shipped materials sample: both flag branches create a borrowed
      // mut ref, then borrow through it and write the frozen parent.
      const sample = check(JSON.parse(fs.readFileSync('materials/borrow-program.json', 'utf8')));
      c.equal(sample.legal, false, 'shipped sample has a real freeze violation');
      c.equal(sample.diagnostics.length, 1, 'one diagnostic position across both branches');
      c.equal(sample.diagnostics[0].code, 'FROZEN', 'sample diagnostic is freeze');
      c.equal(sample.diagnostics[0].verified, true, 'sample witness replays independently');
      c.equal(sample.diagnostics[0].witness.display, '任意取值', 'freeze on both branches needs no flag');
      c.equal(sample.diagnostics[0].occurrences, 2, 'violation occurs on both assignments');

      // The recovery program's own example also demonstrates freeze:
      // an exclusive reborrow freezes its parent until the child ends.
      const freeze = {
        flags: ['b'],
        program: [
          'own A',
          {if: 'b', then: ['mut A as p'], else: ['shared A as s']},
          {if: 'b', then: ['mut p as c', 'write p', 'end c', 'write p'], else: ['read s', 'end s']},
        ],
      };
      const fr = check(freeze);
      c.equal(fr.legal, false, 'write p while c is alive violates the freeze rule');
      c.equal(fr.diagnostics.length, 1, 'one freeze diagnostic');
      const fd = fr.diagnostics[0];
      c.equal(fd.witness.display, 'b=true', 'freeze path requires b=true');
      c.equal(fd.verified, true, 'witness with a flag replays');
      const frt = trace({...freeze, values: {b: true}});
      c.equal(frt.legal, false, 'b=true trace is illegal');
      // steps: 0 own A, 1 branch, 2 mut A as p, 3 branch, 4 mut p as c
      c.equal(bindingIn(frt.steps[4], 'p').frozen, true, 'p frozen while c alive');
      // steps: 5 write p (violation), 6 end c, 7 write p
      c.equal(bindingIn(frt.steps[6], 'p').frozen, false, 'p restored after end c');
      c.equal(frt.steps[7].action, 'ok', 'write p after end c is legal');
    },
  },
];
