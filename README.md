# Fixture Lab — local test runner for fixture isolation and cleanup

A browser-based local test runner for observing test isolation and fixture
cleanup. Tests and fixtures are run in Node.js child processes; the web page
shows every test, every suite fixture and every child event. No test framework
is used and no downloaded or external code is ever executed — scenarios are
data-only JSON.

## Run it

```sh
npm start                 # or: node server.mjs
# FIXTURE_LAB_READY http://127.0.0.1:4787
```

Open the printed URL in a browser. Pick a scenario, choose a clock, and press
**Start run**.

> The server needs permission to bind a local port. In this repository's
> development sandbox that permission is denied (`listen EPERM`), so
> `node server.mjs` cannot be launched here. All the logic and API-contract
> checks still run: `test/run-all.mjs` exercises the HTTP handler in-process
> without opening a socket. To use the browser UI, run `npm start` on a machine
> where local port binding is allowed (or enable
> `sandbox.network.allowLocalBinding: true`).

## Browser walkthrough

1. **Scenario** — choose one of the built-in synthetic scenarios:
   - `normal` — fixture `b` fails init; the test that depends on `b` is
     blocked, while upstream fixture `a` (which did initialise) is still torn
     down.
   - `counterexample` — attempt 1 times out and emits a success *after* its
     deadline; attempt 2 runs in a fresh process with a fresh test fixture
     and determines the outcome.
   - `recovery` — a suite fixture used by two tests survives after the first
     user finishes and is destroyed only after the last user.
   - `blocked-scope` — only tests depending on the failed fixture are
     blocked; other tests keep running.
   - `upstream-chain` — a chain whose tail fails still tears successful
     upstream fixtures down in reverse order.
   - `crash` — a child crash is finalised and retried in a new process.
   - `pause-point` — a real pause point inside a test body step.
   - `cancel-flow` — cancellation tears down everything it created.
2. **Clock** — `real-time` or `manual`. With manual time, nothing advances
   until you press **Advance**, except timeouts triggered by your advances.
3. **Start run** — watch the **Tests**, **Suite fixtures** and **Event log**
   panels fill in live. Every event shows its source (`engine`,
   `suite-host`, `test-child`), child PID, attempt number and fixture id.
4. **Pause / Resume** — pause is forwarded to every live child; a child at a
   step boundary (or in `pause-point`) confirms it with a `pause_state` event.
5. **Cancel** — every in-flight attempt is finalised and the suite fixture
   host tears down whatever is still active before exiting.
6. **Live audit** — shows real init/teardown counts, active process count,
   late (history-only) events, unattributed child events, and a verdict. The
   verdict is computed from the event stream, not from anything printed to a
   terminal.

## Semantics

- **Suite fixtures** are declared with `deps`; a run initialises the
  transitive closure of the fixtures a test needs, in dependency order, before
  that test starts. A fixture is destroyed in reverse init order once its last
  user has finished. Tests that need a fixture whose init failed (or that was
  blocked by such a dependency) are marked `blocked` without starting a child
  and without creating a test fixture. Fixtures that did initialise upstream of
  a failure are still cleaned up.
- **Test fixtures** are created fresh in each attempt, inside that attempt's
  own child process, and torn down at the attempt's end.
- **Timeout, cancellation and crash** all flow through the same finalisation:
  kill the child if needed, finalise the attempt, then allow a retry. A retry
  always gets a new child process and a new test-fixture id (`t#1`, `t#2`, …).
- **Late output** from a superseded or killed attempt is recorded as history
  (shown greyed/italic and excluded from counts when you uncheck “show
  history-only events”), but can never change the status of the current
  attempt.
- **Events** are JSON lines emitted by child processes with
  `runId`, `childPid`, `attempt`, `testId`/`fixtureId`, and a monotonic `seq`,
  so attribution is verifiable rather than inferred.

## Verification

```sh
node task_support/check-inputs.mjs     # materials integrity
node task_support/run-checks.mjs       # grader entry point: required groups
node test/run-all.mjs                  # required + edge + HTTP API groups
```

`task_support/run-checks.mjs` requires `test/checks.mjs` to export `checks`
with exactly the groups `normal`, `counterexample` and `recovery`. Each group
runs the real engine and real child processes and performs assertions on the
resulting snapshots (init/teardown counts, attempt states, late-event
handling, process counts, event attribution). Nothing is reported as passing
unless its assertions executed.

## Layout

```
server.mjs              HTTP server + run registry + scenario validation
src/engine.mjs          run orchestration, retries, finalisation, audit
src/clock.mjs           ManualClock / SystemClock / (child) clocks
src/scenarios.mjs       built-in synthetic scenarios (data only)
runner/fixture-host.mjs long-lived suite-fixture host process
runner/test-child.mjs   one process per test attempt
runner/steps.mjs        data-step interpreter (no eval)
public/                 browser UI
test/checks.mjs         required check groups
test/edge-checks.mjs    extra semantic checks
test/server-checks.mjs  API contract checks (in-process)
```
