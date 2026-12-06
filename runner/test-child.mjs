// Child process for exactly one test attempt. It owns that attempt's private
// test-fixture lifetime; the parent kills it and starts a fresh one on retry.

import fs from 'node:fs';
import { StepMachine, StepFailure, Cancelled } from './steps.mjs';

const specPath = process.argv[2];
const spec = JSON.parse(fs.readFileSync(specPath, 'utf8'));

let seq = 0;
function emit(kind, extra = {}) {
  seq += 1;
  process.stdout.write(
    JSON.stringify({
      v: 1,
      kind,
      runId: spec.runId,
      attempt: spec.attempt,
      testId: spec.testId,
      childPid: process.pid,
      seq,
      at: Date.now(),
      ...extra,
    }) + '\n'
  );
}

let initialized = false;
let tearingDown = false;

// On timeout (or cancellation) the parent sends SIGTERM. The attempt's own
// fixture still exists in this process, so it gets a real teardown before the
// process exits. A configured late-success attempt additionally reports a
// success *after* its deadline: the parent files that as history and never
// lets it promote the retried attempt.
process.on('SIGTERM', () => {
  if (tearingDown) return;
  const finish = async () => {
    if (initialized) await teardown(true);
    if (spec.late_pass_on_sigterm) {
      emit('late_output', { testId: spec.testId, attempt: spec.attempt, note: 'success delivered after the deadline' });
      emit('test_pass', { testId: spec.testId, attempt: spec.attempt, late: true });
    }
    emit('test_attempt_end', { attempt: spec.attempt, status: 'terminated' });
    process.exit(0);
  };
  finish().catch(() => process.exit(0));
});

const machine = new StepMachine({
  emit,
  onPauseState: (paused) => emit('pause_state', { paused }),
});

process.stdin.on('data', (chunk) => {
  for (const line of chunk.toString().split('\n')) {
    if (!line) continue;
    let cmd;
    try {
      cmd = JSON.parse(line);
    } catch {
      continue;
    }
    if (cmd.type === 'pause') machine.requestPause();
    if (cmd.type === 'resume') machine.resume();
    if (cmd.type === 'cancel') machine.cancel();
  }
});

emit('test_attempt_start', { attempt: spec.attempt, testId: spec.testId, fixtureId: spec.fixtureId });

try {
  emit('fixture_init_start', {
    fixtureId: spec.fixtureId,
    suiteId: spec.suiteId ?? null,
    fixtureLevel: 'test',
    attempt: spec.attempt,
  });
  try {
    await machine.runSteps(spec.fixture.lifecycle?.init_steps, { phase: 'init', fixtureId: spec.fixtureId });
    initialized = true;
    emit('fixture_init_ok', {
      fixtureId: spec.fixtureId,
      suiteId: spec.suiteId ?? null,
      fixtureLevel: 'test',
      attempt: spec.attempt,
    });
  } catch (error) {
    if (error instanceof Cancelled) throw error;
    const reason = error instanceof StepFailure ? error.message : String(error?.message || error);
    emit('fixture_init_fail', {
      fixtureId: spec.fixtureId,
      suiteId: spec.suiteId ?? null,
      fixtureLevel: 'test',
      attempt: spec.attempt,
      reason,
    });
    emit('test_blocked', { attempt: spec.attempt, testId: spec.testId, reason, by: spec.fixtureId });
  }

  if (!initialized) {
    // No fixture was created, so nothing needs cleaning up here.
    emit('test_attempt_end', { attempt: spec.attempt, status: 'blocked' });
    process.exit(0);
  }

  await machine.runSteps(spec.body_steps, { phase: 'body', fixtureId: spec.fixtureId });
  emit('test_pass', { attempt: spec.attempt, testId: spec.testId });
  await teardown(initialized);
  emit('test_attempt_end', { attempt: spec.attempt, status: 'pass' });
  process.exit(0);
} catch (error) {
  if (error instanceof Cancelled) {
    emit('test_attempt_end', { attempt: spec.attempt, status: 'cancelled' });
    await teardown(initialized);
    process.exit(0);
  }
  const reason = error instanceof StepFailure ? error.message : String(error?.message || error);
  emit('test_fail', { attempt: spec.attempt, testId: spec.testId, reason });
  await teardown(initialized);
  emit('test_attempt_end', { attempt: spec.attempt, status: 'fail' });
  process.exit(0);
}

async function teardown(wasInitialized) {
  if (!wasInitialized) return;
  // Teardown always runs, on a machine that cannot be paused or cancelled.
  tearingDown = true;
  const teardownMachine = new StepMachine({ emit });
  emit('fixture_teardown_start', {
    fixtureId: spec.fixtureId,
    suiteId: spec.suiteId ?? null,
    fixtureLevel: 'test',
    attempt: spec.attempt,
  });
  try {
    await teardownMachine.runSteps(spec.fixture.lifecycle?.teardown_steps, {
      phase: 'teardown',
      fixtureId: spec.fixtureId,
    });
    emit('fixture_teardown_ok', {
      fixtureId: spec.fixtureId,
      suiteId: spec.suiteId ?? null,
      fixtureLevel: 'test',
      attempt: spec.attempt,
    });
  } catch (error) {
    const reason = error instanceof StepFailure ? error.message : String(error?.message || error);
    emit('fixture_teardown_fail', {
      fixtureId: spec.fixtureId,
      suiteId: spec.suiteId ?? null,
      fixtureLevel: 'test',
      attempt: spec.attempt,
      reason,
    });
  }
  emit('test_attempt_end_clean', { attempt: spec.attempt, activeCount: 0 });
}
