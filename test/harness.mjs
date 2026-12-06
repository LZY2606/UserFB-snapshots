import { RunEngine } from '../src/engine.mjs';
import { ManualClock } from '../src/clock.mjs';
import { getScenario, SCENARIOS } from '../src/scenarios.mjs';

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

// Runs a scenario to completion against the real engine and real child
// processes. With manual:true the run uses a ManualClock; `driver(event,
// engine, clock)` decides when virtual time moves, exactly like clicking
// "Advance" in the browser. Without a driver nothing auto-advances, so a
// hanging test stays hung (and the harness times out) rather than the clock
// quietly rescuing it.
export async function runScenario(id, { manual = false, timeoutMs = 60000, driver = null } = {}) {
  const scenario = typeof id === 'string' ? getScenario(id) : id;
  if (!scenario) throw new Error(`unknown scenario ${id}`);
  const clock = manual ? new ManualClock() : undefined;
  const engine = new RunEngine({ clock });

  if (manual && driver) {
    engine.onEvent = (event) => {
      try {
        driver(event, engine, clock);
      } catch {}
    };
  }

  const run = engine.start(scenario);
  await Promise.race([
    run,
    sleep(timeoutMs).then(() => {
      throw new Error(`scenario ${scenario.id} timed out in harness`);
    }),
  ]);
  return engine.snapshot();
}

// Manual-clock driver: advance virtual time once by `ms` the first time an
// event matching `predicate(event, engine)` is seen, mirroring the browser's
// "Advance clock" button. The returned promise is fire-and-forget on purpose;
// the engine keeps running on the event loop.
export function advanceOnceAfter(predicate, ms) {
  let fired = false;
  return (event, engine, clock) => {
    if (fired || !predicate(event, engine)) return undefined;
    fired = true;
    return clock.advance(ms);
  };
}

export function eventsOf(snapshot, kind) {
  return snapshot.events.filter((event) => event.kind === kind);
}

export function testFinished(snapshot, testId) {
  const event = eventsOf(snapshot, 'test_finished').find((e) => e.testId === testId);
  return event ? event.status : null;
}

export function attemptState(snapshot, testId, attemptNo) {
  const attempt = snapshot.attempts.find((a) => a.testId === testId && a.attemptNo === attemptNo);
  return attempt ? attempt.state : null;
}

export function eventsForAttempt(snapshot, testId, attemptNo) {
  return snapshot.events.filter((e) => e.testId === testId && e.attempt === attemptNo);
}

export { SCENARIOS, RunEngine, ManualClock, sleep };
