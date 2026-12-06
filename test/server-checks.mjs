// Integration checks for the browser-facing API contract. Requests are
// dispatched in-process to the real server handler, which drives the real
// engine and real child processes. No socket is needed, so the checks also
// work in sandboxes where local port binding is denied.

import { validateScenario } from '../server.mjs';
import { callApi } from './inproc-api.mjs';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function testFinishedStatus(snapshot, testId) {
  const event = snapshot.events.find((e) => e.kind === 'test_finished' && e.testId === testId);
  return event ? event.status : null;
}

async function waitFor(runId, predicate, timeoutMs = 20000) {
  const deadline = Date.now() + timeoutMs;
  for (;;) {
    const { data } = await callApi('GET', `/api/runs/${runId}`);
    if (predicate(data)) return data;
    if (Date.now() > deadline) throw new Error('timed out waiting for run state');
    await sleep(80);
  }
}

export const serverChecks = {
  async run(c) {
    const list = await callApi('GET', '/api/scenarios');
    c.equal(list.status, 200, 'scenario list endpoint responds');
    c.ok(Array.isArray(list.data.scenarios) && list.data.scenarios.length >= 3, 'scenarios are listed');
    c.ok(
      list.data.scenarios.some((s) => s.id === 'normal'),
      'the required normal scenario is exposed'
    );

    // The browser UI assets are served from the same origin.
    const index = await callApi('GET', '/');
    c.equal(index.status, 200, 'index page is served');
    c.ok(index.data.text.includes('Fixture Lab'), 'index page is the runner UI');
    c.ok(index.data.text.includes('/app.js'), 'index page loads the UI script');
    const appJs = await callApi('GET', '/app.js');
    c.equal(appJs.status, 200, 'UI script is served');
    const css = await callApi('GET', '/style.css');
    c.equal(css.status, 200, 'UI stylesheet is served');
    const missing = await callApi('GET', '/nope.js');
    c.equal(missing.status, 404, 'unknown static path is a 404');

    const bad = await callApi('POST', '/api/runs', { scenarioId: 'nope' });
    c.equal(bad.status, 404, 'unknown scenario is rejected');

    // Data-only validation rejects anything that looks like code.
    let rejected = false;
    try {
      validateScenario({
        id: 'x',
        fixtures: [],
        tests: [{ id: 't', body_steps: [{ eval: 'require("child_process")' }] }],
      });
    } catch {
      rejected = true;
    }
    c.ok(rejected, 'scenario steps with unsupported keys are rejected');

    let rejectedUrl = false;
    try {
      validateScenario({ id: 'y', fixtures: [], tests: [{ id: 't', body_steps: [{ note: 'x' }], download: 'http://evil' }] });
    } catch {
      rejectedUrl = true;
    }
    let rejectedRetry = false;
    try {
      validateScenario({
        id: 'z',
        fixtures: [],
        tests: [{ id: 't', retry_plan: { 1: { kind: 'pass', fn: 'x' } } }],
      });
    } catch {
      rejectedRetry = true;
    }
    c.ok(rejectedRetry, 'retry plan entries are checked key by key');

    const started = await callApi('POST', '/api/runs', { scenarioId: 'normal', clock: 'system' });
    c.equal(started.status, 201, 'run starts');
    c.ok(started.data.runId, 'run id is returned');
    c.equal(started.data.manual, false, 'real-time clock requested');

    const snap = await waitFor(started.data.runId, (d) => d.done);
    c.equal(snap.status, 'finished', 'normal scenario finishes over the API');
    c.equal(snap.audit.activeProcessCount, 0, 'no process survives the API-driven run');
    c.equal(snap.audit.suiteInits.a, 1, 'suite fixture a initialised once');
    c.equal(snap.audit.teardowns.a, 1, 'suite fixture a torn down once');
    c.equal(snap.audit.testFixtureInits['t#1'], undefined, 'blocked test created no test fixture');
    const finishedEvent = snap.events.find((e) => e.kind === 'test_finished' && e.testId === 't');
    c.equal(finishedEvent?.status, 'blocked', 'test t is blocked, not silently passed');
    c.equal(snap.audit.unattributedChildEvents, 0, 'all API-driven events are attributed');

    // Event polling: a since-cursor never returns duplicates.
    const first = await callApi('GET', `/api/runs/${started.data.runId}/events?since=0`);
    c.ok(first.data.events.length > 0, 'event stream is populated');
    const cursor = first.data.lastSeq;
    const second = await callApi('GET', `/api/runs/${started.data.runId}/events?since=${cursor}`);
    c.equal(second.data.events.length, 0, 'event cursor returns no duplicates');

    // Manual-clock controls are rejected on a real-time run.
    const adv = await callApi('POST', `/api/runs/${started.data.runId}/advance`, { ms: 100 });
    c.equal(adv.status, 409, 'advance is refused for a real-time run');

    // A validated custom scenario (data only) runs end to end.
    const custom = await callApi('POST', '/api/runs', {
      clock: 'system',
      scenario: {
        id: 'custom',
        title: 'custom submitted scenario',
        fixtures: [
          {
            id: 'f',
            suite: 'C',
            lifecycle: { init_steps: [{ sleep_ms: 15 }], teardown_steps: [{ sleep_ms: 15 }] },
          },
        ],
        tests: [
          {
            id: 'u',
            suite: 'C',
            needs: ['f'],
            test_fixture: { lifecycle: { init_steps: [{ sleep_ms: 10 }], teardown_steps: [{ sleep_ms: 10 }] } },
            body_steps: [{ sleep_ms: 10 }],
          },
        ],
      },
    });
    c.equal(custom.status, 201, 'validated custom scenario starts');
    const customSnap = await waitFor(custom.data.runId, (d) => d.done);
    c.equal(customSnap.status, 'finished', 'custom scenario finishes');
    c.equal(testFinishedStatus(customSnap, 'u'), 'pass', 'custom test passes');
    c.equal(customSnap.audit.suiteInits.f, 1, 'custom suite fixture initialised once');
    c.equal(customSnap.audit.teardowns.f, 1, 'custom suite fixture torn down once');

    // Manual-clock run: pause, resume and advance all wired through the API.
    const manual = await callApi('POST', '/api/runs', { scenarioId: 'pause-point', clock: 'manual' });
    c.equal(manual.status, 201, 'manual-clock run starts');
    c.equal(manual.data.manual, true, 'manual clock requested');

    const pausedSnap = await waitFor(manual.data.runId, (d) => d.events.some((e) => e.kind === 'pause'));
    c.ok(
      pausedSnap.events.some((e) => e.kind === 'pause_state' && e.paused === true),
      'child announced a real pause point'
    );
    c.ok(Array.isArray(pausedSnap.childPaused) && pausedSnap.childPaused.length >= 1, 'the API exposes which child is parked');

    const pauseRes = await callApi('POST', `/api/runs/${manual.data.runId}/pause`, {});
    c.equal(pauseRes.status, 200, 'pause is accepted');
    c.equal(pauseRes.data.paused, true, 'engine reports itself paused');
    const resume = await callApi('POST', `/api/runs/${manual.data.runId}/resume`, {});
    c.equal(resume.status, 200, 'resume is accepted');
    c.equal(resume.data.paused, false, 'engine reports itself resumed');

    const advanced = await callApi('POST', `/api/runs/${manual.data.runId}/advance`, { ms: 5000 });
    c.equal(advanced.status, 200, 'advance is accepted on a manual-clock run');
    c.ok(advanced.data.clockNow >= 5000, 'virtual clock moved forward');

    const done = await waitFor(manual.data.runId, (d) => d.done);
    c.equal(done.status, 'finished', 'manual-clock run finishes after resume + advance');
    c.equal(done.audit.activeProcessCount, 0, 'manual-clock run leaves no live process');
    c.equal(done.audit.testFixtureInits['t#1'], 1, 'pause-point test fixture initialised once');
    c.equal(done.audit.teardowns['t#1'], 1, 'pause-point test fixture torn down once');
  },
};
