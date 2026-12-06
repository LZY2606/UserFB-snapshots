// Local HTTP server: serves the browser UI and exposes run controls.
// It only runs bundled scenarios or validated data-only scenarios; it never
// fetches or executes code from the network or from uploaded URLs.

import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { RunEngine } from './src/engine.mjs';
import { ManualClock, SystemClock } from './src/clock.mjs';
import { SCENARIOS, getScenario } from './src/scenarios.mjs';

const here = path.dirname(fileURLToPath(import.meta.url));
const PUBLIC = path.join(here, 'public');
const PORT = Number(process.env.PORT) || 4787;

const runs = new Map();

function json(res, code, body) {
  const data = JSON.stringify(body);
  res.writeHead(code, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
  res.end(data);
}

function readBody(req, limit = 256 * 1024) {
  return new Promise((resolve, reject) => {
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > limit) {
        reject(new Error('payload too large'));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      try {
        resolve(chunks.length ? JSON.parse(Buffer.concat(chunks).toString('utf8')) : {});
      } catch {
        reject(new Error('invalid JSON body'));
      }
    });
    req.on('error', reject);
  });
}

// ---- scenario validation ---------------------------------------------------
// Custom scenarios are plain data: every step key is whitelisted and coerced;
// no URL, import, or function is ever accepted.

const STEP_KEYS = new Set(['sleep_ms', 'gate', 'pause', 'fail', 'reason', 'crash', 'exit_code', 'note']);
const RETRY_KINDS = new Set(['pass', 'timeout_hang', 'timeout_with_late_success', 'crash', 'fail']);
const MAX_STEPS = 80;

// Only these keys may appear at each level. Anything else — URLs, module
// paths, imports, functions — is rejected rather than silently ignored, so a
// scenario can never smuggle code or a download into the runner.
const SCENARIO_KEYS = new Set(['id', 'title', 'defaults', 'fixtures', 'tests']);
const FIXTURE_KEYS = new Set(['id', 'suite', 'deps', 'lifecycle']);
const LIFECYCLE_KEYS = new Set(['init_steps', 'teardown_steps']);
const TEST_KEYS = new Set(['id', 'suite', 'needs', 'timeout_ms', 'max_attempts', 'test_fixture', 'body_steps', 'retry_plan']);
const RETRY_ENTRY_KEYS = new Set(['kind', 'exit_code', 'reason', 'sleep_ms']);

function rejectUnknownKeys(value, allowed, where) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) throw new Error(`${where} must be an object`);
  for (const key of Object.keys(value)) {
    if (!allowed.has(key)) throw new Error(`${where} has unsupported key "${key}"`);
  }
}

function sanitizeSteps(steps, where) {
  if (!Array.isArray(steps)) throw new Error(`${where} must be an array`);
  if (steps.length > MAX_STEPS) throw new Error(`${where} has too many steps`);
  return steps.map((raw, i) => {
    if (!raw || typeof raw !== 'object') throw new Error(`${where}[${i}] must be an object`);
    const step = {};
    for (const key of Object.keys(raw)) {
      if (!STEP_KEYS.has(key)) throw new Error(`${where}[${i}] has unsupported step key "${key}"`);
      const value = raw[key];
      if (key === 'sleep_ms') step.sleep_ms = Math.max(0, Math.min(600000, Number(value) || 0));
      else if (key === 'exit_code') step.exit_code = Math.max(0, Math.min(255, Number(value) || 0));
      else if (key === 'pause' || key === 'fail' || key === 'crash') step[key] = value === true;
      else step[key] = String(value).slice(0, 400);
    }
    return step;
  });
}

function sanitizeRetryPlan(plan, where) {
  if (plan == null) return undefined;
  if (typeof plan !== 'object' || Array.isArray(plan)) throw new Error(`${where} must be an object`);
  const clean = {};
  for (const [key, value] of Object.entries(plan)) {
    const n = Number(key);
    if (!Number.isInteger(n) || n < 1 || n > 20) throw new Error(`${where} key "${key}" invalid`);
    rejectUnknownKeys(value, RETRY_ENTRY_KEYS, `${where}[${key}]`);
    if (!RETRY_KINDS.has(value.kind)) throw new Error(`${where} kind "${value.kind}" unsupported`);
    clean[n] = {
      kind: value.kind,
      exit_code: value.exit_code == null ? undefined : Math.max(0, Math.min(255, Number(value.exit_code) || 0)),
      reason: value.reason == null ? undefined : String(value.reason).slice(0, 400),
      sleep_ms: value.sleep_ms == null ? undefined : Math.max(0, Math.min(600000, Number(value.sleep_ms) || 0)),
    };
  }
  return clean;
}

export function validateScenario(input) {
  rejectUnknownKeys(input, SCENARIO_KEYS, 'scenario');
  if (typeof input.id !== 'string' || !input.id.trim()) throw new Error('scenario.id required');
  const fixtures = Array.isArray(input.fixtures) ? input.fixtures : [];
  const tests = Array.isArray(input.tests) ? input.tests : [];
  const fixtureIds = new Set();

  const cleanFixtures = fixtures.map((f, index) => {
    rejectUnknownKeys(f, FIXTURE_KEYS, `fixtures[${index}]`);
    if (typeof f.id !== 'string' || !f.id.trim()) throw new Error(`fixtures[${index}].id required`);
    const id = f.id.trim().slice(0, 80);
    if (fixtureIds.has(id)) throw new Error(`duplicate fixture id "${id}"`);
    fixtureIds.add(id);
    const deps = Array.isArray(f.deps) ? f.deps.map((d) => String(d).slice(0, 80)) : [];
    const lifecycle = f.lifecycle ?? {};
    rejectUnknownKeys(lifecycle, LIFECYCLE_KEYS, `fixture ${id} lifecycle`);
    return {
      id,
      suite: String(f.suite ?? id).slice(0, 80),
      deps,
      lifecycle: {
        init_steps: sanitizeSteps(lifecycle.init_steps ?? [], `fixture ${id} init`),
        teardown_steps: sanitizeSteps(lifecycle.teardown_steps ?? [], `fixture ${id} teardown`),
      },
    };
  });

  const cleanTests = tests.map((t, index) => {
    rejectUnknownKeys(t, TEST_KEYS, `tests[${index}]`);
    if (typeof t.id !== 'string' || !t.id.trim()) throw new Error(`tests[${index}].id required`);
    const id = t.id.trim().slice(0, 80);
    const needs = Array.isArray(t.needs) ? t.needs.map((n) => String(n).slice(0, 80)) : [];
    for (const dep of needs) if (!fixtureIds.has(dep)) throw new Error(`test ${id} needs unknown fixture "${dep}"`);
    const testFixture = t.test_fixture ?? {};
    const fixtureLifecycle = testFixture.lifecycle ?? {};
    rejectUnknownKeys(fixtureLifecycle, LIFECYCLE_KEYS, `test ${id} fixture lifecycle`);
    return {
      id,
      suite: t.suite == null ? null : String(t.suite).slice(0, 80),
      needs,
      timeout_ms:
        t.timeout_ms == null ? undefined : Math.max(50, Math.min(600000, Number(t.timeout_ms) || 0)),
      max_attempts: t.max_attempts == null ? undefined : Math.max(1, Math.min(10, Number(t.max_attempts) || 0)),
      test_fixture: {
        lifecycle: {
          init_steps: sanitizeSteps(fixtureLifecycle.init_steps ?? [], `test ${id} fixture init`),
          teardown_steps: sanitizeSteps(fixtureLifecycle.teardown_steps ?? [], `test ${id} fixture teardown`),
        },
      },
      body_steps: sanitizeSteps(t.body_steps ?? [], `test ${id} body`),
      retry_plan: sanitizeRetryPlan(t.retry_plan, `test ${id} retry_plan`),
    };
  });

  return {
    id: input.id.trim().slice(0, 120),
    title: String(input.title || input.id).slice(0, 240),
    defaults: {
      timeout_ms: Math.max(50, Math.min(600000, Number(input.defaults?.timeout_ms) || 8000)),
      max_attempts: Math.max(1, Math.min(10, Number(input.defaults?.max_attempts) || 1)),
    },
    fixtures: cleanFixtures,
    tests: cleanTests,
  };
}

// ---- static files ---------------------------------------------------------

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
};

async function serveStatic(req, res) {
  const urlPath = decodeURIComponent((req.url || '/').split('?')[0]);
  const relative = urlPath === '/' ? 'index.html' : urlPath.replace(/^\/+/, '');
  const file = path.join(PUBLIC, relative);
  if (!file.startsWith(PUBLIC)) {
    res.writeHead(403, { 'content-type': 'text/plain' });
    res.end('forbidden');
    return;
  }
  try {
    const data = await fs.promises.readFile(file);
    res.writeHead(200, { 'content-type': MIME[path.extname(file)] || 'application/octet-stream', 'cache-control': 'no-store' });
    res.end(data);
  } catch {
    res.writeHead(404, { 'content-type': 'text/plain' });
    res.end('not found');
  }
}

// ---- server ---------------------------------------------------------------

let runCounter = 0;

async function startRun(body) {
  let scenario;
  if (body.scenarioId) {
    scenario = getScenario(String(body.scenarioId));
    if (!scenario) return { error: `unknown scenario "${body.scenarioId}"`, code: 404 };
  } else if (body.scenario) {
    scenario = validateScenario(body.scenario);
  } else {
    return { error: 'provide scenarioId or scenario', code: 400 };
  }

  const manual = body.clock === 'manual';
  const clock = manual ? new ManualClock() : new SystemClock();
  const engine = new RunEngine({ clock });
  runCounter += 1;
  const id = `run-${runCounter}-${Date.now().toString(36)}`;

  const record = {
    id,
    engine,
    clock,
    manual,
    done: false,
    startedAt: Date.now(),
  };
  runs.set(id, record);

  engine
    .start({ ...scenario, id: scenario.id })
    .catch((error) => engine.engineEvent('run_failed', { reason: String(error?.message || error) }))
    .finally(() => {
      record.done = true;
    });

  return { status: 201, body: { runId: id, manual, scenarioId: scenario.id } };
}

export async function handleRequest(req, res) {
  try {
    const url = new URL(req.url || '/', `http://${req.headers.host || '127.0.0.1'}`);
    const parts = url.pathname.split('/').filter(Boolean);

    if (req.method === 'GET' && url.pathname === '/api/scenarios') {
      json(res, 200, { scenarios: SCENARIOS });
      return;
    }

    if (req.method === 'POST' && url.pathname === '/api/runs') {
      const started = await startRun(await readBody(req));
      json(res, started.code || started.status, started.error ? { error: started.error } : started.body);
      return;
    }

    if (parts[0] === 'api' && parts[1] === 'runs' && parts[2]) {
      const record = runs.get(parts[2]);
      if (!record) {
        json(res, 404, { error: 'unknown run' });
        return;
      }
      const action = parts[3] || '';

      if (req.method === 'GET' && action === '') {
        json(res, 200, { ...record.engine.snapshot(), done: record.done, manual: record.manual, clockNow: record.clock.now });
        return;
      }
      if (req.method === 'GET' && action === 'events') {
        const since = Number(url.searchParams.get('since') || 0);
        const events = record.engine.events.filter((e) => e.seq > since);
        json(res, 200, {
          events,
          history: record.engine.history.filter((e) => e.seq > since),
          lastSeq: record.engine.sequence,
          done: record.done,
        });
        return;
      }
      if (req.method === 'POST') {
        const body = await readBody(req);
        if (action === 'pause') {
          const ok = record.engine.pause();
          json(res, 200, { ok, paused: record.engine.paused });
          return;
        }
        if (action === 'resume') {
          const ok = record.engine.resume();
          json(res, 200, { ok, paused: record.engine.paused });
          return;
        }
        if (action === 'cancel') {
          await record.engine.cancel();
          json(res, 200, { ok: true, status: record.engine.status });
          return;
        }
        if (action === 'advance') {
          if (!record.manual) {
            json(res, 409, { error: 'this run uses a real-time clock' });
            return;
          }
          const ms = Math.max(0, Math.min(3600000, Number(body.ms) || 0));
          await record.clock.advance(ms);
          json(res, 200, { ok: true, clockNow: record.clock.now });
          return;
        }
        json(res, 404, { error: `unknown action "${action}"` });
        return;
      }
      json(res, 405, { error: 'method not allowed' });
      return;
    }

    if (req.method === 'GET') {
      await serveStatic(req, res);
      return;
    }
    json(res, 404, { error: 'not found' });
  } catch (error) {
    json(res, 400, { error: String(error?.message || error) });
  }
}

const server = http.createServer(handleRequest);

export function startServer({ port = PORT } = {}) {
  return new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, '127.0.0.1', () => {
      server.off('error', reject);
      resolve(server);
    });
  });
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  startServer()
    .then((s) => {
      const { port } = s.address();
      console.log(`FIXTURE_LAB_READY http://127.0.0.1:${port}`);
    })
    .catch((error) => {
      console.error('server failed:', error.message);
      process.exit(1);
    });
}

export { server, runs };
