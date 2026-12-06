import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { makeAssert } from './assert-lib.mjs';
import { runScenario, advanceOnceAfter, eventsOf, testFinished } from './harness.mjs';
import { RunEngine } from '../src/engine.mjs';
import { getScenario } from '../src/scenarios.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, '..');

function assertScenarioShape(scenario) {
  const fixtureIds = new Set(scenario.fixtures.map((f) => f.id));
  for (const fixture of scenario.fixtures) {
    for (const dep of fixture.deps || []) {
      if (!fixtureIds.has(dep)) throw new Error(`fixture ${fixture.id} depends on unknown ${dep}`);
    }
  }
  for (const test of scenario.tests) {
    for (const need of test.needs || []) {
      if (!fixtureIds.has(need)) throw new Error(`test ${test.id} needs unknown ${need}`);
    }
  }
}

// ---------------------------------------------------------------------------
// normal: b fails init. Test t depends on a and b -> blocked. a initialised
// successfully and must still be torn down exactly once, in reverse order.
// b never initialised, so it must never claim a teardown.
// ---------------------------------------------------------------------------
async function runNormal(c) {
  const scenario = getScenario('normal');
  assertScenarioShape(scenario);
  c.ok(scenario, 'built-in normal scenario exists');

  const snap = await runScenario('normal');
  c.equal(snap.status, 'finished', 'normal run finishes');
  c.equal(testFinished(snap, 't'), 'blocked', 'dependent test is blocked');

  const initA = eventsOf(snap, 'fixture_init_ok').filter((e) => e.fixtureId === 'a');
  const initB = eventsOf(snap, 'fixture_init_ok').filter((e) => e.fixtureId === 'b');
  const failB = eventsOf(snap, 'fixture_init_fail').filter((e) => e.fixtureId === 'b');
  const tdA = eventsOf(snap, 'fixture_teardown_ok').filter((e) => e.fixtureId === 'a');
  const tdB = eventsOf(snap, 'fixture_teardown_ok').filter((e) => e.fixtureId === 'b');

  c.equal(snap.audit.suiteInits.a, 1, 'a really initialised once');
  c.equal(initB.length, 0, 'b never reported a successful init');
  c.equal(failB.length, 1, 'b init failure was reported');
  c.equal(snap.audit.teardowns.a, 1, 'a really torn down once');
  c.equal(tdB.length, 0, 'b did not pretend to be torn down');
  c.equal(tdA.length, 1, 'a teardown event exists');

  // b is blocked before a teardown (a must outlive its last user).
  const blockIdx = snap.events.findIndex((e) => e.kind === 'test_finished' && e.testId === 't' && e.status === 'blocked');
  const tdAIdx = snap.events.findIndex((e) => e.kind === 'fixture_teardown_ok' && e.fixtureId === 'a');
  c.ok(blockIdx >= 0 && tdAIdx > blockIdx, 'a is torn down only after the blocked test is decided');
  c.equal(snap.audit.activeProcesses.length, 0, 'no process remains alive after the run');
  c.equal(snap.audit.unattributedChildEvents, 0, 'every child event is attributed to a spawned process');
}

// ---------------------------------------------------------------------------
// counterexample: attempt 1 times out and emits a success after its deadline.
// That late success must be history only: attempt 2 must run in a fresh child
// with a fresh test fixture and must be the one that determines the result.
// ---------------------------------------------------------------------------
async function runCounterexample(c) {
  const scenario = getScenario('counterexample');
  assertScenarioShape(scenario);
  c.ok(scenario, 'built-in counterexample scenario exists');

  // Manual clock: advance virtual time so attempt 1 runs past its deadline.
  // The advance happens once attempt 1's own test fixture has really
  // initialised, exactly like a user pressing "Advance" mid-run.
  const snap = await runScenario('counterexample', {
    manual: true,
    driver: advanceOnceAfter(
      (event) => event.source === 'test-child' && event.kind === 'fixture_init_ok' && event.attempt === 1,
      2500
    ),
    timeoutMs: 30000,
  });
  c.equal(snap.status, 'finished', 'counterexample run finishes');
  c.equal(testFinished(snap, 't'), 'pass', 'test t ultimately passes via a fresh retry');

  const attempt1 = snap.attempts.find((a) => a.attemptNo === 1);
  const attempt2 = snap.attempts.find((a) => a.attemptNo === 2);
  c.equal(attempt1.state, 'timeout', 'attempt 1 is finalized as timeout');
  c.equal(attempt2.state, 'pass', 'attempt 2 is the passing attempt');
  c.ok(attempt1.childPid !== attempt2.childPid, 'retry uses a brand-new child process');
  c.ok(attempt1.fixtureId !== attempt2.fixtureId, 'retry uses a brand-new test fixture id');

  const late = snap.events.filter((e) => e.late);
  c.ok(late.length > 0, 'late output from the dead attempt was recorded');
  c.ok(late.every((e) => e.attempt === 1), 'late output belongs to attempt 1 only');
  c.ok(late.some((e) => e.kind === 'test_pass'), 'the late success was captured as history');
  c.equal(attempt2.lateEventsIgnored, 0, 'attempt 2 ignored no events of its own');

  // Attempt 1's pass line must not have been allowed to set the attempt state.
  const idxLatePass = snap.events.findIndex((e) => e.kind === 'test_pass' && e.attempt === 1);
  const idx1Finalized = snap.events.findIndex((e) => e.kind === 'attempt_finalized' && e.attempt === 1);
  c.ok(idxLatePass >= 0, 'attempt 1 late pass exists in the event log');
  c.equal(attempt1.state, 'timeout', 'attempt 1 stayed timed out despite the late pass');

  // Fresh test fixture: it must have been initialised exactly once in attempt 2.
  c.equal(snap.audit.testFixtureInits['t#1'], 1, 'attempt 1 created its own test fixture');
  c.equal(snap.audit.testFixtureInits['t#2'], 1, 'attempt 2 created a second, separate test fixture');
  c.equal(snap.audit.teardowns['t#1'], 1, 'attempt 1 fixture was torn down by its own process');
  c.equal(snap.audit.teardowns['t#2'], 1, 'attempt 2 fixture was torn down at attempt end');
  c.equal(snap.audit.activeProcesses.length, 0, 'no child process outlived the run');
}

// ---------------------------------------------------------------------------
// recovery: a suite fixture required by two tests stays alive after the first
// user finishes, and is torn down only after the second (its last user) ends.
// ---------------------------------------------------------------------------
async function runRecovery(c) {
  const scenario = getScenario('recovery');
  assertScenarioShape(scenario);
  c.ok(scenario, 'built-in recovery scenario exists');

  const snap = await runScenario('recovery');
  c.equal(snap.status, 'finished', 'recovery run finishes');
  c.equal(testFinished(snap, 't1'), 'pass', 'first user passes');
  c.equal(testFinished(snap, 't2'), 'pass', 'second user passes');
  c.equal(snap.audit.suiteInits.a, 1, 'a initialised exactly once');
  c.equal(snap.audit.suiteInits.b, 1, 'b initialised exactly once');
  c.equal(snap.audit.teardowns.a, 1, 'a torn down exactly once');
  c.equal(snap.audit.teardowns.b, 1, 'b torn down exactly once');

  const t1Done = snap.events.findIndex((e) => e.kind === 'test_finished' && e.testId === 't1');
  const tdA = snap.events.findIndex((e) => e.kind === 'fixture_teardown_ok' && e.fixtureId === 'a');
  const t2Done = snap.events.findIndex((e) => e.kind === 'test_finished' && e.testId === 't2');
  const tdB = snap.events.findIndex((e) => e.kind === 'fixture_teardown_ok' && e.fixtureId === 'b');
  c.ok(tdA > t1Done, 'a survives the end of its first user');
  c.ok(tdA > t2Done, 'a is torn down only after its last user');
  c.ok(tdB > t2Done, 'b is torn down after its last user');
  c.ok(tdB < tdA, 'b, initialised after a, is torn down before a');
  c.equal(snap.audit.activeProcesses.length, 0, 'all processes are gone at run end');
}

export const checks = [
  {
    name: 'normal',
    async run(c) {
      await runNormal(c);
    },
  },
  {
    name: 'counterexample',
    async run(c) {
      await runCounterexample(c);
    },
  },
  {
    name: 'recovery',
    async run(c) {
      await runRecovery(c);
    },
  },
];

// Extra coverage kept separate from the three required groups so
// task_support/run-checks.mjs sees exactly normal/counterexample/recovery.
export const extraChecks = [
  {
    name: 'edge-cases',
    async run(c) {
      const { runEdgeCases } = await import('./edge-checks.mjs');
      await runEdgeCases(c);
    },
  },
  {
    name: 'http',
    async run(c) {
      const { serverChecks } = await import('./server-checks.mjs');
      await serverChecks.run(c);
    },
  },
];
