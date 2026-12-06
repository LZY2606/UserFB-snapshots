// Extra edge-case coverage: blocked scoping, crash retry, cancellation cleanup,
// and the audit's event attribution. These are not part of the required three
// check groups but are used by test/run-all.mjs.

import { runScenario, testFinished } from './harness.mjs';
import { RunEngine } from '../src/engine.mjs';
import { getScenario } from '../src/scenarios.mjs';

export async function runEdgeCases(c) {
  // --- upstream chain ------------------------------------------------------
  // a -> b -> c -> d, where c fails init. a and b really initialised; d is
  // blocked; the test needing d is blocked. a and b must still be torn down,
  // in reverse order, exactly once each.
  const chain = await runScenario('upstream-chain');
  c.equal(chain.status, 'finished', 'upstream-chain run finishes');
  c.equal(testFinished(chain, 't'), 'blocked', 'test depending on the chain is blocked');
  c.equal(chain.audit.suiteInits.a, 1, 'upstream a initialised once');
  c.equal(chain.audit.suiteInits.b, 1, 'upstream b initialised once');
  c.equal(chain.audit.suiteInits.c ?? 0, 0, 'failed c never counted as initialised');
  c.equal(chain.audit.suiteInits.d ?? 0, 0, 'blocked d never counted as initialised');
  c.equal(chain.audit.teardowns.a, 1, 'upstream a torn down despite the later failure');
  c.equal(chain.audit.teardowns.b, 1, 'upstream b torn down despite the later failure');
  c.equal(chain.audit.teardowns.c ?? 0, 0, 'failed c did not pretend to tear down');
  const tb = chain.events.findIndex((e) => e.kind === 'fixture_teardown_ok' && e.fixtureId === 'b');
  const ta = chain.events.findIndex((e) => e.kind === 'fixture_teardown_ok' && e.fixtureId === 'a');
  c.ok(tb >= 0 && ta > tb, 'b (initialised after a) is torn down before a');
  c.equal(chain.audit.activeProcesses.length, 0, 'no process survives the upstream chain');

  // --- blocked scoping -----------------------------------------------------
  const blocked = await runScenario('blocked-scope');
  c.equal(blocked.status, 'finished', 'blocked-scope run finishes');
  c.equal(testFinished(blocked, 't-ok'), 'pass', 'healthy test before the failure still passes');
  c.equal(testFinished(blocked, 't-bad'), 'blocked', 'only the dependent test is blocked');
  c.equal(testFinished(blocked, 't-ok2'), 'pass', 'healthy test after the failure still passes');
  c.equal(blocked.audit.suiteInits.ok, 1, 'shared healthy suite fixture initialised once');
  c.equal(blocked.audit.suiteInits.bad ?? 0, 0, 'failed suite fixture never counted as initialised');
  c.equal(blocked.audit.teardowns.ok, 1, 'shared healthy suite fixture torn down once');
  c.equal(blocked.audit.teardowns['needs-bad'], undefined, 'blocked suite fixture never torn down');
  c.equal(blocked.audit.testFixtureInits['t-bad#1'], undefined, 'blocked test never created a test fixture');
  c.equal(blocked.audit.testFixtureInits['t-ok#1'], 1, 'first healthy test used exactly one test fixture');
  c.equal(blocked.audit.testFixtureInits['t-ok2#1'], 1, 'second healthy test used a separate test fixture');
  c.equal(blocked.audit.activeProcesses.length, 0, 'no process survives blocked-scope');

  // --- crash retry ---------------------------------------------------------
  const crash = await runScenario('crash');
  c.equal(crash.status, 'finished', 'crash scenario finishes');
  c.equal(testFinished(crash, 't'), 'pass', 'test passes after a crash retry');
  const a1 = crash.attempts.find((a) => a.attemptNo === 1);
  const a2 = crash.attempts.find((a) => a.attemptNo === 2);
  c.equal(a1.state, 'crashed', 'attempt 1 is finalized as crashed');
  c.equal(a2.state, 'pass', 'attempt 2 passes');
  c.ok(a1.childPid !== a2.childPid, 'crash retry spawned a new child');
  c.equal(crash.audit.testFixtureInits['t#1'], 1, 'crashed attempt created its own fixture');
  c.equal(crash.audit.testFixtureInits['t#2'], 1, 'retry created a fresh fixture');
  c.equal(crash.audit.teardowns['t#2'], 1, 'retry fixture was cleaned up');
  c.equal(crash.audit.suiteInits.s, 1, 'suite fixture initialised once across the retry');
  c.equal(crash.audit.teardowns.s, 1, 'suite fixture torn down once');

  // --- cancellation -------------------------------------------------------
  const engine = new RunEngine({});
  let cancelled = false;
  engine.onEvent = (event) => {
    if (!cancelled && event.kind === 'fixture_init_ok' && event.fixtureLevel === 'test') {
      cancelled = true;
      engine.cancel();
    }
  };
  const cancelSnap = await engine.start(getScenario('cancel-flow'));
  c.equal(cancelSnap.status, 'cancelled', 'cancel stops the run');
  c.equal(cancelSnap.audit.activeProcesses.length, 0, 'cancellation leaves no live process');
  c.equal(cancelSnap.audit.suiteInits.s, 1, 'suite fixture really initialised once');
  c.equal(cancelSnap.audit.teardowns.s, 1, 'suite fixture torn down exactly once after cancel');
  const attempt = cancelSnap.attempts[0];
  c.equal(attempt.state, 'cancelled', 'in-flight attempt is finalized as cancelled');
  c.ok(
    cancelSnap.events.some((e) => e.kind === 'test_finished' && e.status === 'cancelled'),
    'test outcome recorded as cancelled'
  );

  // --- pause point --------------------------------------------------------
  // The child parks itself at a step marked pause:true; the engine must
  // surface that as a real pause and Resume must release it so the test
  // completes on its own merits.
  const pauseEngine = new RunEngine({});
  let resumed = false;
  pauseEngine.onEvent = (event) => {
    if (!resumed && event.kind === 'pause_state' && event.paused === true) {
      resumed = true;
      setTimeout(() => pauseEngine.resume(), 50);
    }
  };
  const pauseRun = await pauseEngine.start(getScenario('pause-point'));
  c.equal(pauseRun.status, 'finished', 'pause-point run finishes');
  c.ok(pauseRun.events.some((e) => e.kind === 'pause'), 'the child reached its pause point');
  c.ok(pauseRun.events.some((e) => e.kind === 'resume'), 'the engine released the paused child');
  c.equal(testFinished(pauseRun, 't'), 'pass', 'test passes after the pause is resumed');
  c.equal(pauseRun.audit.testFixtureInits['t#1'], 1, 'paused attempt created exactly one fixture');
  c.equal(pauseRun.audit.teardowns['t#1'], 1, 'paused attempt cleaned its fixture up');
  c.equal(pauseRun.audit.activeProcesses.length, 0, 'pause-point leaves no live process');

  // --- attribution --------------------------------------------------------
  const normal = await runScenario('normal');
  c.equal(normal.audit.unattributedChildEvents, 0, 'every child event maps to a tracked process');
  c.equal(normal.audit.wrongRunEvents, 0, 'every event belongs to the current run');
  const childEventPids = new Set(normal.events.filter((e) => e.source !== 'engine').map((e) => e.childPid));
  c.ok(childEventPids.size >= 1, 'events carry child pids');
  for (const pid of childEventPids) {
    c.ok(/^\d+$/.test(String(pid)), `child pid ${pid} is a real process id`);
  }
}
