// Suite-fixture host: one long-lived child process that owns all suite-level
// fixture lifetimes for a run. It is driven by commands from the engine and
// executes only JSON data steps from the manifest; it never imports or
// evaluates manifest-provided code.

import fs from 'node:fs';
import { StepMachine, StepFailure, Cancelled } from './steps.mjs';

const spec = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));

let seq = 0;
function emit(kind, extra = {}) {
  seq += 1;
  process.stdout.write(
    JSON.stringify({ v: 1, kind, runId: spec.runId, childPid: process.pid, seq, at: Date.now(), ...extra }) + '\n'
  );
}

const machine = new StepMachine({
  emit,
  onPauseState: (paused) => emit('pause_state', { paused }),
});

const fixtureById = new Map(spec.fixtures.map((f) => [f.id, f]));

// Each fixture has one of: idle | initializing | active | failed | blocked | gone
const state = new Map();
for (const f of spec.fixtures) state.set(f.id, 'idle');

const activeOrder = []; // ids currently active, in the order they initialised
let activeCount = 0;
let cancelled = false;

const isActive = (id) => state.get(id) === 'active';
const isDead = (id) => ['failed', 'blocked'].includes(state.get(id));

function depsActive(f) {
  return (f.deps || []).every((d) => isActive(d));
}
function depsDead(f) {
  return (f.deps || []).some((d) => isDead(d));
}

function status() {
  return {
    active: [...state.entries()].filter(([, s]) => s === 'active').map(([id]) => id),
    failed: [...state.entries()].filter(([, s]) => s === 'failed').map(([id]) => id),
    blocked: [...state.entries()].filter(([, s]) => s === 'blocked').map(([id]) => id),
    idle: [...state.entries()].filter(([, s]) => s === 'idle').map(([id]) => id),
    activeCount,
    activeOrder: [...activeOrder],
  };
}

async function initOne(fixture) {
  state.set(fixture.id, 'initializing');
  emit('fixture_init_start', {
    fixtureId: fixture.id,
    suiteId: fixture.suite,
    fixtureLevel: 'suite',
    deps: fixture.deps || [],
  });
  try {
    await machine.runSteps(fixture.init_steps, { phase: 'init', fixtureId: fixture.id });
    if (cancelled) throw new Cancelled();
    state.set(fixture.id, 'active');
    activeOrder.push(fixture.id);
    activeCount += 1;
    emit('fixture_init_ok', { fixtureId: fixture.id, suiteId: fixture.suite, fixtureLevel: 'suite', activeCount });
  } catch (error) {
    if (error instanceof Cancelled) {
      state.set(fixture.id, 'failed');
      emit('fixture_init_cancelled', { fixtureId: fixture.id, suiteId: fixture.suite, fixtureLevel: 'suite' });
      throw error;
    }
    const reason = error instanceof StepFailure ? error.message : String(error?.message || error);
    state.set(fixture.id, 'failed');
    emit('fixture_init_fail', { fixtureId: fixture.id, suiteId: fixture.suite, fixtureLevel: 'suite', reason });
  }
}

// Brings a dependency closure to its final state (active or failed/blocked).
async function ensureClosure(ids) {
  const closure = new Set();
  const visit = (id) => {
    if (closure.has(id)) return;
    closure.add(id);
    const fixture = fixtureById.get(id);
    if (fixture) for (const dep of fixture.deps || []) visit(dep);
  };
  for (const id of ids) visit(id);

  while (!cancelled) {
    const ready = [...closure].filter((id) => state.get(id) === 'idle' && depsActive(fixtureById.get(id)));
    if (ready.length > 0) {
      const results = await Promise.allSettled(ready.map((id) => initOne(fixtureById.get(id))));
      for (const result of results) if (result.status === 'rejected' && !cancelled) break;
      continue;
    }
    const dead = [...closure].filter((id) => state.get(id) === 'idle' && depsDead(fixtureById.get(id)));
    for (const id of dead) {
      state.set(id, 'blocked');
      emit('fixture_blocked', {
        fixtureId: id,
        suiteId: fixtureById.get(id).suite,
        fixtureLevel: 'suite',
        reason: 'dependency failed',
      });
    }
    const stuck = [...closure].filter((id) => state.get(id) === 'idle');
    for (const id of stuck) {
      state.set(id, 'failed');
      emit('fixture_init_fail', {
        fixtureId: id,
        suiteId: fixtureById.get(id).suite,
        fixtureLevel: 'suite',
        reason: 'dependency cycle or missing dependency',
      });
    }
    if (![...closure].some((id) => state.get(id) === 'initializing')) break;
  }
  return {...status()};
}

// Reverse order of the fixtures' actual init order.
async function teardownIds(ids) {
  const teardownMachine = new StepMachine({ emit });
  const targets = ids.filter((id) => state.get(id) === 'active');
  const ordered = targets
    .slice()
    .sort((a, b) => activeOrder.indexOf(b) - activeOrder.indexOf(a));
  for (const id of ordered) {
    const fixture = fixtureById.get(id);
    emit('fixture_teardown_start', { fixtureId: id, suiteId: fixture.suite, fixtureLevel: 'suite' });
    try {
      await teardownMachine.runSteps(fixture.teardown_steps, { phase: 'teardown', fixtureId: id });
      emit('fixture_teardown_ok', { fixtureId: id, suiteId: fixture.suite, fixtureLevel: 'suite' });
    } catch (error) {
      const reason = error instanceof StepFailure ? error.message : String(error?.message || error);
      emit('fixture_teardown_fail', { fixtureId: id, suiteId: fixture.suite, fixtureLevel: 'suite', reason });
    }
    state.set(id, 'gone');
    const at = activeOrder.indexOf(id);
    if (at >= 0) activeOrder.splice(at, 1);
    activeCount -= 1;
    emit('fixture_active_changed', { fixtureId: id, activeCount, reason: 'teardown' });
  }
  return ordered;
}

emit('host_start', { runId: spec.runId, fixtureIds: spec.fixtures.map((f) => f.id), ...status() });

let buf = '';
process.stdin.setEncoding('utf8');
process.stdin.on('data', (chunk) => {
  buf += chunk;
  let nl;
  while ((nl = buf.indexOf('\n')) >= 0) {
    const line = buf.slice(0, nl);
    buf = buf.slice(nl + 1);
    if (!line.trim()) continue;
    let cmd;
    try {
      cmd = JSON.parse(line);
    } catch {
      continue;
    }
    handle(cmd).catch((error) => emit('host_error', { reason: String(error?.message || error) }));
  }
});

async function handle(cmd) {
  switch (cmd.type) {
    case 'pause':
      machine.requestPause();
      emit('pause_requested', { requestId: cmd.requestId ?? null });
      return;
    case 'resume':
      machine.resume();
      emit('resume_requested', { requestId: cmd.requestId ?? null });
      return;
    case 'cancel':
      cancelled = true;
      machine.cancel();
      emit('cancel_ack', { requestId: cmd.requestId ?? null });
      return;
    case 'init': {
      const result = await ensureClosure(cmd.ids || []);
      emit('fixtures_status', { requestId: cmd.requestId ?? null, ...result });
      return;
    }
    case 'teardown': {
      const torn = await teardownIds(cmd.ids || []);
      emit('teardown_done', { requestId: cmd.requestId ?? null, torn, activeCount });
      return;
    }
    case 'finish': {
      const remaining = [...state.entries()].filter(([, s]) => s === 'active').map(([id]) => id);
      emit('finish_requested', { remaining });
      await teardownIds(remaining);
      emit('host_exit', { requestId: cmd.requestId ?? null, activeCount });
      process.exit(0);
      return;
    }
    default:
      emit('unknown_command', { type: String(cmd.type) });
  }
}

// If the parent disappears without finishing, still tear down what is active.
process.stdin.on('end', () => {
  const remaining = [...state.entries()].filter(([, s]) => s === 'active').map(([id]) => id);
  teardownIds(remaining).finally(() => process.exit(0));
});
