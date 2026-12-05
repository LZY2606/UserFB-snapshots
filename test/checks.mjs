// Real-implementation checks for the application network fault drill.
//
// Each group drives the actual Go engine through cmd/harness (a JSON adapter
// over the same internal/sim package the HTTP server uses). No Python, no
// network access, no mocked scheduler.

import fs from 'node:fs';
import path from 'node:path';
import {spawnSync} from 'node:child_process';

const repo = process.cwd();
const tmp = path.join(repo, '.tmp');
const harness = path.join(tmp, 'harness');

function goEnv() {
  return {
    ...process.env,
    GOCACHE: path.join(repo, '.gocache'),
    GOPATH: path.join(repo, '.gopath'),
    GOTELEMETRY: 'off',
    GOFLAGS: '-mod=mod',
  };
}

function goSourcesNewerThan(bin) {
  const binTime = fs.statSync(bin).mtimeMs;
  const roots = ['internal', 'cmd'];
  const walk = (dir) => {
    for (const entry of fs.readdirSync(dir, {withFileTypes: true})) {
      const p = path.join(dir, entry.name);
      if (entry.isDirectory()) walk(p);
      else if (entry.name.endsWith('.go') && fs.statSync(p).mtimeMs > binTime) return true;
    }
    return false;
  };
  return roots.some((r) => walk(path.join(repo, r)));
}

function buildHarness() {
  fs.mkdirSync(tmp, {recursive: true});
  if (fs.existsSync(harness) && !goSourcesNewerThan(harness)) return;
  const built = spawnSync('go', ['build', '-o', harness, './cmd/harness'], {
    cwd: repo,
    env: goEnv(),
    encoding: 'utf8',
    timeout: 120000,
  });
  if (built.status !== 0) {
    throw new Error('cannot build Go harness: ' + (built.stderr || built.error?.message));
  }
}

// Runs one batch of commands in a single harness process. Sessions created in
// the batch stay addressable for the rest of the batch.
function runGo(commands) {
  buildHarness();
  const run = spawnSync(harness, [], {
    cwd: repo,
    env: goEnv(),
    input: JSON.stringify({commands}),
    encoding: 'utf8',
    timeout: 60000,
  });
  const raw = run.stdout || run.stderr || '';
  let out;
  try {
    out = JSON.parse(raw);
  } catch {
    throw new Error('harness produced invalid JSON: ' + (run.error?.message || raw));
  }
  if (run.status !== 0 || !out.ok) {
    throw new Error('Go harness rejected commands: ' + (out.error || raw));
  }
  return out.results;
}

function lastState(results) {
  for (let i = results.length - 1; i >= 0; i--) {
    if (results[i].state) return results[i].state;
  }
  throw new Error('no state returned by harness');
}

function pageView(state) {
  const cur = state.requests.find((r) => r.id === state.currentRequest) || null;
  return {
    clock: state.clock,
    page: state.pageStatus,
    current: state.currentRequest,
    received: cur ? cur.received : '',
    confirmed: cur ? cur.confirmedBytes : 0,
  };
}

const checks = [
  {
    name: 'normal',
    async run(c) {
      // Same virtual millisecond: seq decides. C is created while A runs, so it
      // gets a larger seq than the already-queued B and runs after it.
      const [probe] = runGo([
        {
          op: 'probe',
          probe: {
            queue: [[10, 1, 'A'], [10, 2, 'B']],
            creates: {A: [[10, 3, 'C']]},
            advance: 10,
          },
        },
      ]);
      c.equal(probe.executed.map((e) => e.Label), ['A', 'B', 'C'], 'same time executes by (time, seq); created C runs after queued B');
      c.equal(probe.executed[2].Seq, 3, 'runtime-created event receives a larger seq');

      // Advancing to 10 executes only the event due at 5, never the 20 one.
      const [due] = runGo([
        {op: 'probe', probe: {queue: [[5, 1, 'due'], [20, 2, 'future']], creates: {}, advance: 10}},
      ]);
      c.equal(due.executed.map((e) => e.Label), ['due'], 'only already-due events run');

      // Real download transport: headers and byte chunks at their script times.
      const results = runGo([
        {op: 'create', session: 'normal'},
        {op: 'start', session: 'normal', request: 'r1'},
        {op: 'advance', session: 'normal', to: 25},
      ]);
      const state = lastState(results);
      c.equal(pageView(state).received, 'hello ', 'partial download shows the bytes actually received');
      c.equal(pageView(state).confirmed, 6, 'confirmed byte count comes from delivered chunks');
      c.equal(pageView(state).clock, 25, 'virtual clock equals the advance target');
      c.ok(state.queue.some((e) => e.time === 30), 'events after the target remain queued');
      c.equal(state.pageStatus, 'loading', 'page stays loading until the completion event');
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      const results = runGo([
        {op: 'create', session: 'stale'},
        {op: 'start', session: 'stale', request: 'r1'},
        {op: 'advance', session: 'stale', to: 40},
        {op: 'cancel', session: 'stale', request: 'r1'},
        {op: 'retry', session: 'stale', request: 'r2'},
        {op: 'advance', session: 'stale', to: 60},
        {op: 'state', session: 'stale'},
        {op: 'advance', session: 'stale', to: 70},
      ]);
      const mid = results[6].state;
      const done = lastState(results);
      // r1's unowned late completion is due at 60 and lands while r2 loads.
      c.equal(mid.pageStatus, 'loading', 'retry is still loading after the stale completion lands');
      c.equal(mid.currentRequest, 'r2', 'the retry owns the page');
      c.equal(mid.stale.length, 1, 'late completion for r1 is recorded as stale');
      c.equal(mid.stale[0].requestId, 'r1', 'stale note names the old request');
      const r1 = mid.requests.find((r) => r.id === 'r1');
      c.equal(r1.status, 'cancelled', 'cancelled request cannot be completed by a late reply');
      c.equal(r1.received, 'hello wor', 'cancellation does not rewrite bytes already delivered');
      c.equal(r1.confirmedBytes, 9, 'confirmed bytes survive cancellation');
      c.equal(done.pageStatus, 'completed', 'only the retry completion marks the page successful');
      c.equal(done.currentRequest, 'r2', 'success belongs to the retry request');

      // Direct cancellation: remaining chunk and complete are revoked at once.
      const cut = lastState(
        runGo([
          {op: 'create', session: 'cut'},
          {op: 'start', session: 'cut', request: 'r1'},
          {op: 'advance', session: 'cut', to: 20},
          {op: 'cancel', session: 'cut', request: 'r1'},
          {op: 'advance', session: 'cut', by: 100},
        ])
      );
      c.equal(cut.queue.length, 0, 'cancel removes the request’s remaining events immediately');
      c.equal(pageView(cut).received, 'hello ', 'delivered bytes are not rewritten by cancel');
      c.equal(cut.pageStatus, 'cancelled', 'cancel is reflected on the sample page');

      // Mirror materials/cases.json: r1 delivered "ab", then cancel:r1,
      // retry:r2, late-complete:r1 — a manually injected old reply.
      const injected = runGo([
        {op: 'create', session: 'inject', script: {
          start: {requestId: 'r1', events: [
            {time: 10, action: 'chunk', data: 'ab'},
            {time: 20, action: 'complete'},
          ]},
          retry: {requestId: 'r2', events: [
            {time: 10, action: 'chunk', data: 'cd'},
            {time: 20, action: 'complete'},
          ]},
        }},
        {op: 'start', session: 'inject', request: 'r1'},
        {op: 'advance', session: 'inject', to: 10},
        {op: 'cancel', session: 'inject', request: 'r1'},
        {op: 'retry', session: 'inject', request: 'r2'},
        {op: 'lateComplete', session: 'inject', request: 'r1'},
        {op: 'advance', session: 'inject', to: 20},
        {op: 'state', session: 'inject'},
        {op: 'advance', session: 'inject', to: 30},
      ]);
      const injecting = injected[7].state;
      c.equal(pageView(injecting).received, 'cd', 'retry page keeps its own received bytes');
      c.equal(pageView(injecting).page, 'loading', 'injected old completion does not mark the retry successful');
      c.equal(injecting.stale.length, 1, 'injected old completion is recorded as stale');
      const r1in = injecting.requests.find((r) => r.id === 'r1');
      c.equal(r1in.received, 'ab', 'r1 keeps the bytes delivered before cancellation');
      c.equal(r1in.confirmedBytes, 2, 'r1 confirmed byte count is unchanged');
      c.equal(injecting.requests.find((r) => r.id === 'r2').status, 'loading', 'r2 is still the loading request');
      c.equal(pageView(lastState(injected)).page, 'completed', 'r2 own completion is what marks success');
    },
  },
  {
    name: 'recovery',
    async run(c) {
      // Two sessions have independent clocks and queues.
      const isolated = runGo([
        {op: 'create', session: 'a'},
        {op: 'create', session: 'b'},
        {op: 'start', session: 'a', request: 'r1'},
        {op: 'start', session: 'b', request: 'r1'},
        {op: 'advance', session: 'a', to: 10},
        {op: 'state', session: 'b'},
        {op: 'state', session: 'a'},
      ]);
      const b = isolated[5].state;
      const a = isolated[6].state;
      c.equal(b.clock, 0, 'session b clock is unchanged by advancing a');
      c.equal(b.pageStatus, 'loading', 'b events did not run when a advanced');
      c.equal(b.queue.length, 5, 'b queue is untouched');
      c.equal(a.clock, 10, 'session a advanced independently');
      c.equal(pageView(a).received, '', 'a advanced past headers only');

      // Replay from the script start reproduces the same interface state sequence.
      const replayBatch = runGo([
        {op: 'create', session: 'replay'},
        {op: 'start', session: 'replay', request: 'r1'},
        {op: 'advance', session: 'replay', to: 40},
        {op: 'cancel', session: 'replay', request: 'r1'},
        {op: 'retry', session: 'replay', request: 'r2'},
        {op: 'advance', session: 'replay', to: 70},
        {op: 'advance', session: 'replay', to: 80},
        {op: 'replay', session: 'replay'},
      ]);
      const rep = replayBatch[7].replay;
      c.ok(rep.identical, 'replay from the script start yields the identical state sequence');
      c.equal(rep.replayed.length, rep.original.length, 'replay produces the same number of UI states');
      c.ok(rep.replayed.length > 5, 'the replayed sequence has real transport steps');

      // Advancing while paused is rejected; reading the panel never advances.
      let pauseRejected = false;
      try {
        runGo([
          {op: 'create', session: 'pause'},
          {op: 'start', session: 'pause', request: 'r1'},
          {op: 'pause', session: 'pause', paused: true},
          {op: 'advance', session: 'pause', to: 10},
        ]);
      } catch (err) {
        pauseRejected = /paused/.test(err.message);
      }
      c.ok(pauseRejected, 'advancing while paused is rejected');

      const still = runGo([
        {op: 'create', session: 'still'},
        {op: 'start', session: 'still', request: 'r1'},
        {op: 'pause', session: 'still', paused: true},
        {op: 'state', session: 'still'},
        {op: 'state', session: 'still'},
      ]);
      const panel = still[4].state;
      c.equal(panel.clock, 0, 'refreshing the scheduling panel does not advance the clock');
      c.equal(pageView(panel).received, '', 'panel refresh alone delivers no bytes');
      c.equal(panel.queue.length, 5, 'panel refresh leaves events queued');
    },
  },
];

export {checks};
