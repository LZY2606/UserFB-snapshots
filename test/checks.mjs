// checks.mjs exercises the real Go application: the HTTP handlers, the
// write-session controller, and the planning logic. It speaks to a small Go
// driver over stdin/stdout. The driver runs the actual server handlers
// in-process, which keeps the checks runnable in sandboxes that block local
// port binding; the browser demo uses the same handlers over HTTP.
import {spawn} from 'node:child_process';
import path from 'node:path';

const ROOT = process.cwd();

function blankBank() {
  return {data: 65535, parity: 15, commit: 1};
}

function imageWith(patch) {
  const banks = Array.from({length: 8}, blankBank);
  for (const [i, v] of Object.entries(patch)) banks[Number(i)] = v;
  return {banks};
}

class Driver {
  constructor() {
    this.proc = spawn('go', ['run', './cmd/checkdriver'], {
      cwd: ROOT,
      stdio: ['pipe', 'pipe', 'pipe'],
      env: {...process.env, GOFLAGS: '-buildvcs=false'},
    });
    this.queue = [];
    this.buffer = '';
    this.stderr = '';
    this.proc.stdout.on('data', (d) => this.onData(d));
    this.proc.stderr.on('data', (d) => (this.stderr += d));
  }

  onData(chunk) {
    this.buffer += chunk.toString();
    for (;;) {
      const nl = this.buffer.indexOf('\n');
      if (nl === -1) return;
      const line = this.buffer.slice(0, nl).trim();
      this.buffer = this.buffer.slice(nl + 1);
      if (!line) continue;
      let msg;
      try {
        msg = JSON.parse(line);
      } catch {
        continue;
      }
      const pending = this.queue.shift();
      if (pending) pending.resolve(msg);
    }
  }

  send(payload) {
    return new Promise((resolve, reject) => {
      this.queue.push({resolve, reject});
      this.proc.stdin.write(JSON.stringify(payload) + '\n');
    });
  }

  async reset(image) {
    const r = await this.send({cmd: 'reset', setup: image});
    if (!r.ok) throw new Error('driver reset failed: ' + r.error);
  }

  async get(p) {
    return this.send({cmd: 'call', method: 'GET', path: p});
  }

  async post(p, body = {}) {
    return this.send({cmd: 'call', method: 'POST', path: p, body});
  }

  close() {
    if (this.closed) return;
    this.closed = true;
    try {
      this.proc.stdin.write(JSON.stringify({cmd: 'quit'}) + '\n');
      this.proc.stdin.end();
    } catch {}
    // The driver exits on `quit`; this timer is only a fallback and is unref'd
    // so it never keeps the Node process alive.
    setTimeout(() => this.proc.kill(), 500).unref?.();
  }
}

function json(r) {
  if (!r) throw new Error('no response from driver');
  if (r.body && typeof r.body === 'object') return r.body;
  try {
    return JSON.parse(r.body ?? 'null');
  } catch {
    return null;
  }
}

// Each check group gets its own driver so the child process can be closed
// deterministically when the group finishes. The Go build cache makes the
// repeated `go run` fast after the first group.
function withDriver(fn) {
  return async (c) => {
    const d = new Driver();
    try {
      await fn(d, c);
    } finally {
      d.close();
    }
  };
}

export const checks = [
  {
    name: 'normal',
    run: withDriver(async (d, c) => {
      await d.reset(imageWith({
        0: {data: 0, parity: 0, commit: 0},
      }));

      // Preview for mode 1 must select bank 1 and issue no write action.
      const preview = json(await d.post('/api/plan', {mode: 1, calibration: 0}));
      c.equal(preview.status, 'ready', 'normal preview should be ready');
      c.equal(preview.selectedBank, 1, 'normal should select the next bank');
      c.equal(preview.target.data, 0x0001, 'target data should be 0x0001');
      c.equal(preview.target.parity, 0x1, 'target parity should be 0x1');
      c.ok(preview.audit.writesIssued === 0, 'preview must issue zero write actions');
      c.equal(preview.audit.imageDigestBefore, preview.audit.imageDigestAfter, 'preview must not change the image bytes');

      // The commit step must be last.
      const kinds = preview.steps.map((s) => s.kind);
      c.equal(kinds[kinds.length - 1], 'write-commit', 'commit must be the final step');
      c.ok(kinds.includes('readback-verify'), 'plan must contain a readback verify step');
      c.ok(kinds.indexOf('readback-verify') < kinds.length - 1, 'verify must precede commit');

      // Confirm and run one step at a time. Commit stays 1 until the end.
      const confirmed = json(await d.post('/api/confirm', {planId: preview.planId, digest: preview.digest}));
      c.equal(confirmed.status, 'ready', 'session should be ready after confirm');

      for (let i = 0; i < preview.steps.length - 1; i++) {
        const r = await d.post('/api/step');
        const s = json(r);
        c.ok(r.ok, `step ${i + 1} should succeed`);
        const st = json(await d.get('/api/state'));
        const bank1 = st.banks[1];
        c.equal(bank1.commit, 1, `bank 1 commit must stay 1 before the final step (after step ${i + 1})`);
        c.equal(st.activeBank, 0, `old active bank must remain 0 after step ${i + 1}`);
      }

      const final = json(await d.post('/api/step'));
      c.equal(final.status, 'completed', 'session should complete after commit');
      const end = json(await d.get('/api/state'));
      c.equal(end.banks[1].data, 0x0001, 'committed data should be 0x0001');
      c.equal(end.banks[1].parity, 0x1, 'committed parity should be 0x1');
      c.equal(end.banks[1].commit, 0, 'commit bit should be burned to 0');
      c.equal(end.activeBank, 1, 'new active bank should be 1');
      c.ok(end.session.writeActions === 3, 'three write actions: data, parity, commit');
    }),
  },
  {
    name: 'counterexample',
    run: withDriver(async (d, c) => {
      await d.reset(imageWith({
        0: {data: 0, parity: 0, commit: 0},
        // bit 1 already burned to 0; target 0x0002 needs it back to 1.
        1: {data: 65533, parity: 15, commit: 1},
      }));

      const r = await d.post('/api/plan', {mode: 2, calibration: 0});
      const p = json(r);
      c.equal(p.status, 'ready', 'a later bank should still be usable');
      c.equal(p.selectedBank, 2, 'the incompatible bank 1 must be skipped for bank 2');
      c.equal(p.skipped.length, 1, 'exactly one bank should be recorded as skipped');
      c.equal(p.skipped[0].index, 1, 'skipped bank should be bank 1');
      const conflict = p.skipped[0].conflicts.find((x) => x.field === 'data');
      c.ok(conflict, 'skip reason must include a data conflict');
      c.equal(conflict.conflictBits, [1], 'conflict must name data bit 1');
      c.ok(conflict.explanation.includes('0'), 'conflict explanation must describe the irreversible 0 bit');

      // Irreversible proof: previewing changed nothing, and confirming an
      // invalid plan is not even possible here, but re-previewing an exhausted
      // image must yield zero steps.
      const before = await d.get('/api/state');
      const beforeBytes = json(before).digest;
      const exhausted = json(await d.post('/api/plan', {mode: 1, calibration: 0}));
      const after = json(await d.get('/api/state'));
      c.equal(after.digest, beforeBytes, 'skipped-bank explanation must not alter the image');

      // Now build an image where every later bank conflicts, and prove a plan
      // is refused with no writes and no steps.
      await d.reset(imageWith({
        0: {data: 0, parity: 0, commit: 0},
        1: {data: 65534, parity: 14, commit: 1},
        2: {data: 65534, parity: 14, commit: 1},
        3: {data: 65534, parity: 14, commit: 1},
        4: {data: 65534, parity: 14, commit: 1},
        5: {data: 65534, parity: 14, commit: 1},
        6: {data: 65534, parity: 14, commit: 1},
        7: {data: 65534, parity: 14, commit: 1},
      }));
      const exhaustedState = json(await d.get('/api/state'));
      const refused = json(await d.post('/api/plan', {mode: 1, calibration: 0}));
      c.equal(refused.status, 'exhausted', 'all-conflict image must be refused');
      c.equal(refused.steps.length, 0, 'refused plan must have no steps');
      c.equal(refused.plannedWrites, 0, 'refused plan must plan zero writes');
      c.equal(refused.audit.writesIssued, 0, 'refused plan must issue zero writes');
      c.ok(refused.audit.noWrites, 'refused plan audit must prove no writes');
      c.equal(refused.skipped.length, 7, 'all seven later banks must be explained');
      c.equal(refused.audit.imageDigestAfter, exhaustedState.digest, 'refused plan must leave image untouched');

      const confirmAttempt = await d.post('/api/confirm', {planId: refused.planId || '', digest: refused.digest});
      c.ok(!confirmAttempt.ok, 'confirming a refused plan must fail');
      const finalState = json(await d.get('/api/state'));
      c.equal(finalState.digest, exhaustedState.digest, 'no write may result from the invalid plan');
    }),
  },
  {
    name: 'recovery',
    run: withDriver(async (d, c) => {
      await d.reset(imageWith({
        0: {data: 0, parity: 0, commit: 0},
      }));

      const p = json(await d.post('/api/plan', {mode: 1, calibration: 0}));
      c.equal(p.status, 'ready', 'recovery scenario should start ready');
      await d.post('/api/confirm', {planId: p.planId, digest: p.digest});

      const commitIdx = p.steps.findIndex((s) => s.kind === 'write-commit');
      c.ok(commitIdx === p.steps.length - 1, 'commit must be the last step');

      // Arm an interruption just before the commit and run up to it.
      const armed = await d.post('/api/fault', {stepIndex: commitIdx, mode: 'before-step'});
      c.ok(armed.ok, 'arming a fault point should succeed');
      for (let i = 0; i < commitIdx; i++) {
        const r = await d.post('/api/step');
        c.ok(r.ok, `step before fault (${i}) should succeed`);
      }
      const faulted = json(await d.post('/api/step'));
      c.equal(faulted.status, 'faulted', 'session should fault before commit');

      const mid = json(await d.get('/api/state'));
      c.equal(mid.activeBank, 0, 'old active bank must remain 0 after the interruption');
      c.equal(mid.banks[1].data, 0x0001, 'burned data bits must really remain');
      c.equal(mid.banks[1].parity, 0x1, 'burned parity bits must really remain');
      c.equal(mid.banks[1].commit, 1, 'commit must not be burned');

      // Replan from the current image: bank 1 is compatible and already has
      // data+parity, so only verify and commit remain. No old capacity assumed.
      const replan = json(await d.post('/api/recover', {mode: 1, calibration: 0}));
      c.equal(replan.plan.status, 'ready', 'recovery replan should be ready');
      c.equal(replan.plan.selectedBank, 1, 'recovery should reuse the compatible bank 1');
      c.equal(replan.plan.steps.length, 2, 'recovery plan should only verify + commit');
      c.equal(replan.plan.steps[0].kind, 'readback-verify', 'recovery must re-verify before commit');
      c.equal(replan.plan.steps[1].kind, 'write-commit', 'recovery commit must come after verify');

      // The already-burned bits must not be rewritten.
      const afterReplan = json(await d.get('/api/state'));
      c.equal(afterReplan.banks[1].data, 0x0001, 'replan must not alter already-burned data');
      c.equal(afterReplan.banks[1].parity, 0x1, 'replan must not alter already-burned parity');

      // Finish the recovered session.
      await d.post('/api/confirm', {planId: replan.plan.planId, digest: replan.plan.digest});
      const done = json(await d.post('/api/step'));
      c.ok(done.status === 'running' || done.status === 'completed', 'verify step should run');
      const finished = json(await d.post('/api/step'));
      c.equal(finished.status, 'completed', 'recovered session should complete');
      const end = json(await d.get('/api/state'));
      c.equal(end.banks[1].commit, 0, 'commit should be burned after recovery');
      c.equal(end.activeBank, 1, 'bank 1 should become active');

      // A committed bank with bad parity must be reported as corruption, and
      // recovery must not fall back to an older committed bank.
      await d.reset(imageWith({
        0: {data: 513, parity: 1, commit: 0},     // 0x0201, valid parity
        1: {data: 3, parity: 1, commit: 0},        // 0x0003 needs parity 0; stored 1 => corrupt
      }));
      const corrupt = json(await d.post('/api/plan', {mode: 3, calibration: 0}));
      c.equal(corrupt.status, 'corrupted', 'committed bad parity must be reported as corrupted');
      c.equal(corrupt.activeBank, 1, 'the highest committed bank must be treated as active');
      c.equal(corrupt.steps.length, 0, 'corrupted active must not produce a write plan');
      c.ok(corrupt.message.includes('损坏'), 'corruption message must say the parity is broken');
    }),
  },
];

// A tiny self-test so running the file directly gives feedback without the
// harness. The task harness imports `checks` and runs them with its own `c`.
if (import.meta.url === `file://${path.resolve(process.argv[1] || '')}`) {
  const c = {
    equal(a, b, msg) { if (JSON.stringify(a) !== JSON.stringify(b)) throw new Error(`${msg}: ${JSON.stringify(a)} !== ${JSON.stringify(b)}`); },
    ok(v, msg) { if (!v) throw new Error(msg); },
  };
  for (const group of checks) {
    console.log(`running ${group.name}...`);
    await group.run(c);
    console.log(`  ok ${group.name}`);
  }
  console.log('SELF_TEST_OK');
  process.exit(0);
}
