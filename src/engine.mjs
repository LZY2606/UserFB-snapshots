// Orchestrates one scenario: one long-lived suite-fixture host process plus
// exactly one fresh child process per test attempt.
//
// Guarantees:
//  - Suite fixtures initialise lazily, before the first test that needs them
//    (including transitive dependencies), and are torn down once their last
//    user has finished.
//  - Test fixtures are created fresh in every attempt, inside the attempt's
//    child, and torn down at that attempt's end.
//  - Timeout, cancellation and child crash all funnel through
//    finalizeAttempt(), which kills the process and finalises the attempt
//    before any retry starts.
//  - Every event carries (runId, source, childPid, attempt) so output from a
//    dead attempt is preserved as history but can never change the current
//    attempt's result.

import { spawn as realSpawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { SystemClock } from './clock.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const FIXTURE_HOST = path.join(here, '..', 'runner', 'fixture-host.mjs');
const TEST_CHILD = path.join(here, '..', 'runner', 'test-child.mjs');

let runCounter = 0;

function tempSpecFile(runId, name, data) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'fixture-lab-'));
  const file = path.join(dir, `${name}.json`);
  fs.writeFileSync(file, JSON.stringify({ ...data, runId }));
  return { file, dir };
}

function attachReader(child, onLine) {
  let buffer = '';
  child.stdout.setEncoding('utf8');
  child.stdout.on('data', (chunk) => {
    buffer += chunk;
    let nl;
    while ((nl = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, nl);
      buffer = buffer.slice(nl + 1);
      if (line.trim()) onLine(line);
    }
  });
}

// Attempt plan kinds used by the built-in scenarios and validated custom ones.
function planFor(test, attemptNo) {
  return (test.retry_plan && test.retry_plan[attemptNo]) || { kind: 'pass' };
}

function bodyStepsFor(test, attemptNo) {
  const plan = planFor(test, attemptNo);
  switch (plan.kind) {
    case 'timeout_hang':
    case 'timeout_with_late_success':
      return [{ sleep_ms: 999999 }];
    case 'crash':
      return [{ sleep_ms: 20 }, { crash: true, exit_code: Number(plan.exit_code) || 7 }];
    case 'fail':
      return [{ sleep_ms: Number(plan.sleep_ms) || 20 }, { fail: true, reason: plan.reason || 'synthetic failure' }];
    case 'pass':
    default:
      if (test.retry_plan) return [{ sleep_ms: Number(plan.sleep_ms) || 30 }];
      return test.body_steps || [];
  }
}

export class RunEngine {
  constructor({ clock = new SystemClock(), onEvent = () => {}, spawn = realSpawn, killGraceMs = 500, cwd, runId = null } = {}) {
    this.clock = clock;
    this.onEvent = onEvent;
    this.spawn = spawn;
    this.killGraceMs = killGraceMs;
    this.cwd = cwd || process.cwd();
    this.forcedRunId = runId;
    this.resetState();
    this.status = 'idle';
  }

  resetState() {
    this.runId = null;
    this.scenario = null;
    this.events = [];
    this.history = [];
    this.processes = new Map(); // pid -> {role, attempt, testId, killed, closed}
    this.attempts = new Map();
    this.currentAttemptByTest = new Map();
    this.inits = new Map();
    this.attemptFixtureInits = new Map();
    this.teardowns = new Map();
    this.lateEvents = 0;
    this.fixtureHost = null;
    this.pendingRequests = new Map();
    this.nextRequestId = 1;
    this.sequence = 0;
    this.cancelled = false;
    this.paused = false;
    this.fixtures = { active: [], failed: [], blocked: [], idle: [] };
    this.fixtureUsers = new Map();
    this.teardownRequested = new Set();
    this.childPaused = new Set();
    this._hostQueue = Promise.resolve();
  }

  // ---- events -----------------------------------------------------------

  record(event, { source, extra } = {}) {
    const enriched = {
      runId: this.runId,
      seq: (this.sequence += 1),
      wallAt: Date.now(),
      source,
      ...event,
      ...(extra || {}),
    };
    this.events.push(enriched);
    if (enriched.kind === 'fixture_init_ok' && enriched.fixtureId) {
      this.inits.set(enriched.fixtureId, (this.inits.get(enriched.fixtureId) || 0) + 1);
      if (enriched.fixtureLevel === 'test') {
        this.attemptFixtureInits.set(enriched.fixtureId, (this.attemptFixtureInits.get(enriched.fixtureId) || 0) + 1);
      }
    }
    if (enriched.kind === 'fixture_teardown_ok' && enriched.fixtureId) {
      this.teardowns.set(enriched.fixtureId, (this.teardowns.get(enriched.fixtureId) || 0) + 1);
    }
    this.onEvent(enriched);
    return enriched;
  }

  engineEvent(kind, extra = {}) {
    return this.record({ kind, ...extra }, { source: 'engine' });
  }

  // A child can reach a pause point on its own (a step marked pause:true).
  // Track which pids are currently parked so Resume can release them even
  // when the user never pressed Pause.
  _trackChildPause(event) {
    if (event.kind !== 'pause_state' || event.childPid == null) return;
    if (event.paused === true) this.childPaused.add(event.childPid);
    else this.childPaused.delete(event.childPid);
  }

  // ---- scenario helpers -------------------------------------------------

  fixtureById(id) {
    return (this.scenario?.fixtures || []).find((f) => f.id === id) || null;
  }

  closureOf(ids) {
    const seen = new Set();
    const visit = (id) => {
      if (seen.has(id)) return;
      seen.add(id);
      const fixture = this.fixtureById(id);
      if (fixture) for (const dep of fixture.deps || []) visit(dep);
    };
    for (const id of ids) visit(id);
    return seen;
  }

  _computeFixtureUsers() {
    // How many tests will need each suite fixture, counting transitive deps.
    this.fixtureUsers = new Map();
    for (const fixture of this.scenario.fixtures) this.fixtureUsers.set(fixture.id, 0);
    for (const test of this.scenario.tests) {
      for (const id of this.closureOf(test.needs || [])) {
        this.fixtureUsers.set(id, (this.fixtureUsers.get(id) || 0) + 1);
      }
    }
  }

  // ---- lifecycle --------------------------------------------------------

  async start(scenario) {
    if (this.status !== 'idle' && this.status !== 'stopped') throw new Error(`run already ${this.status}`);
    this.resetState();
    runCounter += 1;
    this.runId = this.forcedRunId || `run-${runCounter}-${Date.now().toString(36)}`;
    this.scenario = scenario;
    this.status = 'running';
    this._computeFixtureUsers();

    this.engineEvent('run_start', {
      title: scenario.title || scenario.id,
      scenarioId: scenario.id,
      fixtures: scenario.fixtures.map((f) => ({
        id: f.id,
        suite: f.suite || f.id,
        deps: f.deps || [],
        users: this.fixtureUsers.get(f.id) || 0,
      })),
      tests: scenario.tests.map((t) => ({ id: t.id, needs: t.needs || [], timeout_ms: this._timeoutFor(t) })),
    });

    await this._startFixtureHost();
    if (this.cancelled) return this._endRun('cancelled');

    for (const test of scenario.tests) {
      if (this.status !== 'running' || this.cancelled) break;
      await this._runTest(test);
    }

    await this._finishSuiteFixtures();
    return this._endRun(this.cancelled ? 'cancelled' : 'finished');
  }

  _endRun(status) {
    this.status = status;
    this.engineEvent('run_end', { status });
    return this.snapshot();
  }

  _timeoutFor(test) {
    return test.timeout_ms ?? this.scenario.defaults?.timeout_ms ?? 10000;
  }

  _maxAttemptsFor(test) {
    return Math.max(1, test.max_attempts || this.scenario.defaults?.max_attempts || 1);
  }

  async _startFixtureHost() {
    const spec = {
      fixtures: this.scenario.fixtures.map((f) => ({
        id: f.id,
        suite: f.suite || f.id,
        deps: f.deps || [],
        init_steps: f.lifecycle?.init_steps || [],
        teardown_steps: f.lifecycle?.teardown_steps || [],
      })),
    };
    const { file, dir } = tempSpecFile(this.runId, 'suite', spec);
    const child = this.spawn(process.execPath, [FIXTURE_HOST, file], {
      cwd: this.cwd,
      stdio: ['pipe', 'pipe', 'pipe'],
    });
    const host = { child, dir, exited: false, pid: child.pid };
    this.fixtureHost = host;
    this.processes.set(child.pid, { role: 'suite-host', attempt: null, testId: null, killed: false, closed: false });
    this.engineEvent('process_spawned', { role: 'suite-host', childPid: child.pid });

    let hostStarted;
    const started = new Promise((resolve) => (hostStarted = resolve));

    attachReader(child, (line) => {
      let record;
      try {
        record = JSON.parse(line);
      } catch {
        this.engineEvent('unparsable_output', { role: 'suite-host', childPid: child.pid, text: line });
        return;
      }
      const event = this.record({ ...record, childPid: child.pid }, { source: 'suite-host' });
      this._trackChildPause(event);
      if (event.kind === 'fixtures_ready' || event.kind === 'fixtures_status') {
        this.fixtures = {
          active: event.active || [],
          failed: event.failed || [],
          blocked: event.blocked || [],
          idle: event.idle || [],
        };
      }
      this._resolveRequest(event);
      if (event.kind === 'host_start') hostStarted(event);
    });
    child.stderr.setEncoding('utf8');
    child.stderr.on('data', (text) =>
      this.engineEvent('child_stderr', { role: 'suite-host', childPid: child.pid, text: String(text) })
    );
    child.on('exit', (code, signal) => {
      const info = this.processes.get(child.pid);
      if (info) info.closed = true;
      host.exited = true;
      this.engineEvent('process_exit', { role: 'suite-host', childPid: child.pid, code, signal });
      this._rejectRequest('suite-host', new Error('suite host exited'));
    });
    child.on('error', (error) => {
      this.engineEvent('process_error', { role: 'suite-host', childPid: child.pid, reason: String(error?.message || error) });
    });

    await Promise.race([
      started,
      new Promise((_, reject) => setTimeout(() => reject(new Error('suite fixture host did not start')), 10000)),
    ]);
    return host;
  }

  _send(command) {
    const host = this.fixtureHost;
    if (!host || host.exited) return false;
    try {
      host.child.stdin.write(JSON.stringify(command) + '\n');
      return true;
    } catch {
      return false;
    }
  }

  _hostRequest(command, expectedKind, timeoutMs = 20000) {
    const host = this.fixtureHost;
    if (!host || host.exited) return Promise.reject(new Error('suite host unavailable'));
    const requestId = this.nextRequestId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pendingRequests.delete(requestId);
        reject(new Error(`suite host did not answer ${command.type}`));
      }, timeoutMs);
      this.pendingRequests.set(requestId, {
        expectedKind,
        resolve: (event) => {
          clearTimeout(timer);
          resolve(event);
        },
        reject: (error) => {
          clearTimeout(timer);
          reject(error);
        },
      });
      if (!this._send({ ...command, requestId })) {
        this.pendingRequests.delete(requestId);
        clearTimeout(timer);
        reject(new Error('suite host unavailable'));
      }
    });
  }

  _resolveRequest(event) {
    const requestId = event.requestId;
    if (requestId == null) return;
    const pending = this.pendingRequests.get(requestId);
    if (!pending) return;
    if (pending.expectedKind && pending.expectedKind !== event.kind) return;
    this.pendingRequests.delete(requestId);
    pending.resolve(event);
  }

  _rejectRequest(role, error) {
    for (const [id, pending] of [...this.pendingRequests]) {
      this.pendingRequests.delete(id);
      pending.reject(error);
    }
  }

  async _finishSuiteFixtures() {
    const host = this.fixtureHost;
    if (!host || host.exited) return;
    try {
      await this._hostRequest({ type: 'finish' }, 'host_exit', 15000);
    } catch {}
    await this._waitForExit(host.child, 4000);
    if (!host.exited) {
      try {
        host.child.kill('SIGKILL');
      } catch {}
      await this._waitForExit(host.child, 1000);
    }
    try {
      fs.rmSync(host.dir, { recursive: true, force: true });
    } catch {}
  }

  _waitForExit(child, ms) {
    if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve(true);
    return new Promise((resolve) => {
      const timer = setTimeout(() => resolve(false), ms);
      child.once('exit', () => {
        clearTimeout(timer);
        resolve(true);
      });
    });
  }

  // ---- tests ------------------------------------------------------------

  async _runTest(test) {
    const needs = test.needs || [];
    const closure = [...this.closureOf(needs)];

    // Initialise only the suite fixtures this test needs (plus deps).
    const status = await this._enqueueHostCommand(
      { type: 'init', ids: needs },
      'fixtures_status',
      60000
    ).catch((error) => {
      this.engineEvent('fixture_init_request_failed', { testId: test.id, reason: String(error?.message || error) });
      return null;
    });
    if (this.cancelled) return;
    const activeIds = (status && status.active) || [];
    const fixturesActive = needs.every((id) => activeIds.includes(id));

    if (!fixturesActive) {
      const blockers = needs.filter((id) => !activeIds.includes(id));
      this.engineEvent('test_blocked', {
        testId: test.id,
        reason: 'suite fixture unavailable: ' + (blockers.join(', ') || needs.join(', ')),
        fixtureIds: blockers.length ? blockers : needs,
        attempt: 0,
      });
      this.engineEvent('test_finished', { testId: test.id, status: 'blocked', attempts: 0 });
      await this._releaseFixtureUsers(closure, test.id);
      return;
    }

    const maxAttempts = this._maxAttemptsFor(test);
    for (let attemptNo = 1; attemptNo <= maxAttempts; attemptNo++) {
      if (this.status !== 'running' || this.cancelled) break;
      const attempt = this._newAttempt(test, attemptNo);
      this.engineEvent('attempt_start', {
        testId: test.id,
        attempt: attemptNo,
        fixtureId: attempt.fixtureId,
        childPid: null,
      });
      const retryable = await this._runAttempt(test, attempt);
      this.engineEvent('attempt_end', {
        testId: test.id,
        attempt: attemptNo,
        fixtureId: attempt.fixtureId,
        status: attempt.state,
        lateEventsIgnored: attempt.lateEventsIgnored || 0,
      });
      if (attempt.state === 'pass' || attempt.state === 'blocked') break;
      if (!retryable || attempt.state === 'cancelled') break;
    }

    const final = this.attempts.get(`${test.id}@${this._attemptCount(test.id)}`);
    this.engineEvent('test_finished', {
      testId: test.id,
      status: final ? final.state : 'skipped',
      attempts: this._attemptCount(test.id),
    });
    // Teardown of a no-longer-used suite fixture must complete before the
    // next test's init command is issued, so it is awaited here.
    await this._releaseFixtureUsers(closure, test.id);
  }

  _attemptCount(testId) {
    return [...this.attempts.values()].filter((a) => a.testId === testId).length;
  }

  _newAttempt(test, attemptNo) {
    const fixtureId = `${test.id}#${attemptNo}`;
    const attempt = {
      key: `${test.id}@${attemptNo}`,
      testId: test.id,
      attemptNo,
      fixtureId,
      state: 'starting',
      childPid: null,
      child: null,
      timedOut: false,
      cancelled: false,
      finalized: false,
      lateEventsIgnored: 0,
    };
    this.attempts.set(attempt.key, attempt);
    this.currentAttemptByTest.set(test.id, attempt);
    return attempt;
  }

  // After a test finishes, decrement user counts and tear down every fixture
  // whose count reached zero. Teardown requests are serialised on one queue
  // so the host never receives overlapping init/teardown commands.
  _releaseFixtureUsers(closure, testId) {
    const release = [];
    for (const id of closure) {
      const remaining = (this.fixtureUsers.get(id) || 1) - 1;
      this.fixtureUsers.set(id, remaining);
      if (remaining <= 0) release.push(id);
    }
    const toTeardown = release.filter((id) => !this.teardownRequested.has(id));
    if (toTeardown.length === 0) return Promise.resolve();
    for (const id of toTeardown) this.teardownRequested.add(id);
    this.engineEvent('suite_fixture_release', { testId, fixtures: toTeardown });
    return this._enqueueHostCommand({ type: 'teardown', ids: toTeardown }, 'teardown_done', 20000).then((event) => {
      this.engineEvent('suite_fixture_teardown_done', { fixtures: event.torn || [], activeCount: event.activeCount });
    });
  }

  // Serialises every host command that mutates fixture state.
  _enqueueHostCommand(command, expectedKind, timeoutMs) {
    const run = () => this._hostRequest(command, expectedKind, timeoutMs);
    const previous = this._hostQueue || Promise.resolve();
    const next = previous.then(run, run).catch((error) => {
      this.engineEvent('host_command_failed', {
        command: command.type,
        reason: String(error?.message || error),
      });
      return null;
    });
    this._hostQueue = next;
    return next;
  }

  _runAttempt(test, attempt) {
    const spec = {
      runId: this.runId,
      testId: test.id,
      attempt: attempt.attemptNo,
      fixtureId: attempt.fixtureId,
      suiteId: test.suite || null,
      fixture: test.test_fixture || { lifecycle: {} },
      body_steps: bodyStepsFor(test, attempt.attemptNo),
      late_pass_on_sigterm: planFor(test, attempt.attemptNo).kind === 'timeout_with_late_success',
    };
    const { file, dir } = tempSpecFile(this.runId, `attempt-${test.id}-${attempt.attemptNo}`, spec);
    attempt.specDir = dir;

    return new Promise((resolve) => {
      let child;
      try {
        child = this.spawn(process.execPath, [TEST_CHILD, file], { cwd: this.cwd, stdio: ['pipe', 'pipe', 'pipe'] });
      } catch (error) {
        this.engineEvent('attempt_spawn_error', {
          testId: test.id,
          attempt: attempt.attemptNo,
          reason: String(error?.message || error),
        });
        attempt.state = 'crashed';
        this._cleanupAttempt(attempt).then(() => resolve(true));
        return;
      }
      attempt.child = child;
      attempt.childPid = child.pid;
      attempt.state = 'running';
      this.processes.set(child.pid, {
        role: 'test-child',
        attempt: attempt.attemptNo,
        testId: test.id,
        killed: false,
        closed: false,
      });
      this.engineEvent('process_spawned', {
        role: 'test-child',
        childPid: child.pid,
        testId: test.id,
        attempt: attempt.attemptNo,
      });

      let settled = false;
      let timer = null;
      const settle = async (why) => {
        if (settled) return;
        settled = true;
        if (timer) this.clock.clearTimeout(timer);
        clearTimeout(realSafety);
        await this._killAndWait(child, attempt);
        this._finalizeAttempt(attempt, why);
        await this._cleanupAttempt(attempt);
        resolve(attempt.state !== 'pass' && attempt.state !== 'blocked' && attempt.state !== 'cancelled');
      };

      attachReader(child, (line) => {
        let record;
        try {
          record = JSON.parse(line);
        } catch {
          this.engineEvent('unparsable_output', {
            role: 'test-child',
            childPid: child.pid,
            attempt: attempt.attemptNo,
            text: line,
          });
          return;
        }
        this._onTestLine(record, attempt, child);
      });
      child.stderr.setEncoding('utf8');
      child.stderr.on('data', (text) =>
        this.engineEvent('child_stderr', {
          role: 'test-child',
          childPid: child.pid,
          testId: test.id,
          attempt: attempt.attemptNo,
          text: String(text),
        })
      );
      child.on('exit', (code, signal) => {
        const info = this.processes.get(child.pid);
        this.childPaused.delete(child.pid);
        if (info) info.closed = true;
        this.engineEvent('process_exit', {
          role: 'test-child',
          childPid: child.pid,
          testId: test.id,
          attempt: attempt.attemptNo,
          code,
          signal,
        });
        if (settled) return;
        if (attempt.state === 'running') {
          // Exit without a terminal event = crash, unless we killed it as part
          // of a deliberate cancellation. Either way it goes through the same
          // finalisation.
          if (attempt.cancelled) {
            attempt.state = 'cancelled';
            this.engineEvent('attempt_cancelled', {
              testId: test.id,
              attempt: attempt.attemptNo,
              reason: signal ? `signal ${signal}` : `exit code ${code}`,
            });
          } else {
            attempt.state = 'crashed';
            this.engineEvent('attempt_crashed', {
              testId: test.id,
              attempt: attempt.attemptNo,
              reason: signal ? `signal ${signal}` : `exit code ${code}`,
            });
          }
        }
        settle('exit');
      });
      child.on('error', (error) => {
        if (!settled) {
          attempt.state = 'crashed';
          this.engineEvent('attempt_crashed', {
            testId: test.id,
            attempt: attempt.attemptNo,
            reason: String(error?.message || error),
          });
          settle('error');
        }
      });

      // Attempt deadline uses the injected clock (manual runs advance it).
      const timeoutMs = this._timeoutFor(test);
      timer = this.clock.setTimeout(() => {
        if (settled || attempt.state !== 'running') return;
        attempt.timedOut = true;
        attempt.state = 'timeout';
        this.engineEvent('attempt_timeout', { testId: test.id, attempt: attempt.attemptNo, timeoutMs });
        settle('timeout');
      }, timeoutMs);

      // Real-time safety net in case the child ignores SIGTERM even when the
      // manual clock never reaches the deadline.
      const realSafety = setTimeout(() => {
        if (!settled && attempt.state === 'running' && attempt.timedOut) {
          try {
            child.kill('SIGKILL');
          } catch {}
        }
      }, Math.max(2000, timeoutMs + 5000));
      realSafety.unref?.();
    });
  }

  async _killAndWait(child, attempt) {
    const info = this.processes.get(child.pid);
    if (!info || info.closed) return;
    this._signal(child, attempt, 'SIGTERM');
    if (await this._waitForExit(child, this.killGraceMs)) return;
    this._signal(child, attempt, 'SIGKILL');
    await this._waitForExit(child, this.killGraceMs);
  }

  _signal(child, attempt, signal) {
    const info = this.processes.get(child.pid);
    if (!info || info.closed) return;
    info.killed = true;
    try {
      child.kill(signal);
    } catch {}
    this.engineEvent('process_killed', {
      role: info.role,
      childPid: child.pid,
      testId: attempt.testId,
      attempt: attempt.attemptNo,
      signal,
    });
  }

  async _cleanupAttempt(attempt) {
    if (attempt.specDir) {
      try {
        fs.rmSync(attempt.specDir, { recursive: true, force: true });
      } catch {}
      attempt.specDir = null;
    }
  }

  _onTestLine(record, attempt, child) {
    const current = this.currentAttemptByTest.get(attempt.testId);
    // Late output is anything that arrives after the attempt's fate is sealed:
    // once it has been finalised, or once the test has moved on to a newer
    // attempt. A success line that arrives after an already-terminal failure
    // state (e.g. a SIGTERM-triggered pass after a timeout) is also history
    // only — it can never promote the attempt.
    const terminalFailure = ['timeout', 'cancelled', 'crashed'].includes(attempt.state);
    const isLate =
      attempt.finalized ||
      current !== attempt ||
      (terminalFailure && ['test_pass', 'test_fail', 'test_blocked', 'test_attempt_end'].includes(record.kind));
    const enriched = this.record(
      {
        ...record,
        childPid: child.pid,
        testId: attempt.testId,
        attempt: attempt.attemptNo,
      },
      { source: 'test-child', extra: isLate ? { late: true } : {} }
    );
    this._trackChildPause(enriched);
    if (isLate) {
      // History only. A late success from a killed attempt must never promote
      // the current attempt.
      this.lateEvents += 1;
      attempt.lateEventsIgnored += 1;
      this.history.push(enriched);
      return;
    }
    if (record.kind === 'test_pass') attempt.state = 'pass';
    else if (record.kind === 'test_fail') attempt.state = 'fail';
    else if (record.kind === 'test_blocked') attempt.state = 'blocked';
    if (record.kind === 'test_attempt_end' && record.status) attempt.state = record.status;
  }

  _finalizeAttempt(attempt, why) {
    if (attempt.state === 'running' || attempt.state === 'starting') attempt.state = 'crashed';
    if (attempt.timedOut) attempt.state = 'timeout';
    if (attempt.cancelled) attempt.state = 'cancelled';
    attempt.finalized = true;
    this.engineEvent('attempt_finalized', {
      testId: attempt.testId,
      attempt: attempt.attemptNo,
      status: attempt.state,
      fixtureId: attempt.fixtureId,
      why,
    });
  }

  // ---- controls ---------------------------------------------------------

  pause() {
    if (this.status !== 'running' || this.paused) return false;
    this.paused = true;
    this.engineEvent('pause_requested', {});
    this._send({ type: 'pause' });
    for (const attempt of this.attempts.values()) {
      if (attempt.state === 'running' && attempt.child) {
        try {
          attempt.child.stdin.write(JSON.stringify({ type: 'pause' }) + '\n');
        } catch {}
      }
    }
    return true;
  }

  resume() {
    if (this.status !== 'running') return false;
    if (!this.paused && this.childPaused.size === 0) return false;
    const requested = this.paused;
    this.paused = false;
    this.engineEvent('resume_requested', { enginePause: requested });
    this._send({ type: 'resume' });
    this._send({ type: 'resume' });
    for (const attempt of this.attempts.values()) {
      if (attempt.state === 'running' && attempt.child) {
        try {
          attempt.child.stdin.write(JSON.stringify({ type: 'resume' }) + '\n');
        } catch {}
      }
    }
    return true;
  }

  async cancel() {
    if (this.status !== 'running') return;
    this.cancelled = true;
    this.engineEvent('cancel_requested', {});
    this._send({ type: 'cancel' });
    for (const attempt of this.attempts.values()) {
      if (attempt.state === 'running' && attempt.child) {
        attempt.cancelled = true;
        try {
          attempt.child.stdin.write(JSON.stringify({ type: 'cancel' }) + '\n');
        } catch {}
        this._signal(attempt.child, attempt, 'SIGTERM');
      }
    }
  }

  async advanceClock(ms) {
    if (typeof this.clock.advance !== 'function') throw new Error('clock is not manual');
    await this.clock.advance(ms);
    return this.clock.now;
  }

  // ---- audit ------------------------------------------------------------

  audit() {
    const activeProcesses = [];
    for (const [pid, info] of this.processes) {
      if (!info.closed) activeProcesses.push({ pid, role: info.role, attempt: info.attempt, testId: info.testId });
    }
    const attributed = new Map();
    let childEvents = 0;
    let unattributedChildEvents = 0;
    let wrongRun = 0;
    for (const event of this.events) {
      if (event.source === 'engine') continue;
      childEvents += 1;
      if (event.runId !== this.runId) wrongRun += 1;
      if (event.childPid == null || !this.processes.has(event.childPid)) {
        unattributedChildEvents += 1;
        continue;
      }
      if (!attributed.has(event.childPid)) attributed.set(event.childPid, 0);
      attributed.set(event.childPid, attributed.get(event.childPid) + 1);
    }
    const suiteInits = Object.fromEntries(
      [...this.inits].filter(([id]) => !id.includes('#'))
    );
    const testFixtureInits = Object.fromEntries(this.attemptFixtureInits);
    return {
      runId: this.runId,
      status: this.status,
      inits: Object.fromEntries(this.inits),
      suiteInits,
      testFixtureInits,
      teardowns: Object.fromEntries(this.teardowns),
      activeProcesses,
      activeProcessCount: activeProcesses.length,
      knownProcessCount: this.processes.size,
      childEvents,
      eventsPerProcess: Object.fromEntries(attributed),
      unattributedChildEvents,
      wrongRunEvents: wrongRun,
      lateEvents: this.lateEvents,
      fixtureUsers: Object.fromEntries(this.fixtureUsers),
    };
  }

  snapshot() {
    return {
      runId: this.runId,
      status: this.status,
      scenario: this.scenario
        ? {
            id: this.scenario.id,
            title: this.scenario.title,
            fixtures: this.scenario.fixtures.map((f) => ({ id: f.id, suite: f.suite, deps: f.deps || [] })),
            tests: this.scenario.tests.map((t) => ({ id: t.id, needs: t.needs || [] })),
          }
        : null,
      fixtures: this.fixtures,
      fixtureUsers: Object.fromEntries(this.fixtureUsers),
      attempts: [...this.attempts.values()].map((a) => ({
        key: a.key,
        testId: a.testId,
        attemptNo: a.attemptNo,
        fixtureId: a.fixtureId,
        state: a.state,
        childPid: a.childPid,
        lateEventsIgnored: a.lateEventsIgnored,
      })),
      events: this.events,
      history: this.history,
      paused: this.paused,
      childPaused: [...this.childPaused],
      manual: this.clock && typeof this.clock.advance === 'function',
      clockNow: this.clock?.now ?? 0,
      audit: this.audit(),
    };
  }
}
