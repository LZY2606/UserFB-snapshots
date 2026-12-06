// Browser UI for Fixture Lab. Everything shown here comes from the engine's
// structured events and audit over HTTP; the page never infers PASS from
// terminal text.

const state = {
  scenarios: [],
  runId: null,
  lastSeq: 0,
  events: [],
  snapshot: null,
  pollTimer: null,
};

const els = {
  select: document.getElementById('scenario-select'),
  clock: document.getElementById('clock-select'),
  start: document.getElementById('start-btn'),
  pause: document.getElementById('pause-btn'),
  resume: document.getElementById('resume-btn'),
  cancel: document.getElementById('cancel-btn'),
  advance: document.getElementById('advance-btn'),
  advanceMs: document.getElementById('advance-ms'),
  banner: document.getElementById('run-banner'),
  runState: document.getElementById('run-state'),
  runMeta: document.getElementById('run-meta'),
  tests: document.getElementById('tests-table').querySelector('tbody'),
  fixtures: document.getElementById('fixtures-table').querySelector('tbody'),
  events: document.getElementById('events-table').querySelector('tbody'),
  eventCount: document.getElementById('event-count'),
  showLate: document.getElementById('show-late'),
  auditVerdict: document.getElementById('audit-verdict'),
  auditActive: document.getElementById('audit-active'),
  auditKnown: document.getElementById('audit-known'),
  auditInits: document.getElementById('audit-inits'),
  auditTeardowns: document.getElementById('audit-teardowns'),
  auditLate: document.getElementById('audit-late'),
  auditUnattributed: document.getElementById('audit-unattributed'),
  auditWrongrun: document.getElementById('audit-wrongrun'),
  auditClock: document.getElementById('audit-clock'),
  problems: document.getElementById('audit-problems'),
};

async function api(method, path, body) {
  const res = await fetch(path, {
    method,
    headers: body ? { 'content-type': 'application/json' } : undefined,
    body: body ? JSON.stringify(body) : undefined,
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data;
}

function badge(status) {
  const cls = String(status || 'unknown').replace(/[^a-z-]/gi, '');
  return `<span class="badge ${cls}">${escapeHtml(status)}</span>`;
}

function escapeHtml(value) {
  return String(value ?? '').replace(/[&<>"']/g, (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
}

function detailFor(event) {
  const bits = [];
  if (event.reason) bits.push(`reason: ${event.reason}`);
  if (event.why) bits.push(`why: ${event.why}`);
  if (event.signal) bits.push(`signal: ${event.signal}`);
  if (event.code != null) bits.push(`exit: ${event.code}`);
  if (event.status && event.kind !== 'test_finished') bits.push(`status: ${event.status}`);
  if (event.activeCount != null) bits.push(`active: ${event.activeCount}`);
  if (event.late) bits.push('history only');
  if (event.note) bits.push(event.note);
  if (event.torn && event.torn.length) bits.push(`torn: ${event.torn.join(', ')}`);
  if (event.fixtures && event.fixtures.length) bits.push(`fixtures: ${event.fixtures.join(', ')}`);
  if (event.timeoutMs != null) bits.push(`timeout ${event.timeoutMs}ms`);
  if (event.text) bits.push(event.text.trim().slice(0, 160));
  return bits.join(' · ');
}

function renderEvents() {
  const showLate = els.showLate.checked;
  const visible = state.events.filter((e) => showLate || !e.late);
  els.eventCount.textContent = `${visible.length} events${state.events.length !== visible.length ? ` (${state.events.length - visible.length} hidden)` : ''}`;
  const rows = visible
    .slice(-400)
    .map(
      (e) => `<tr class="${e.late ? 'late' : ''}">
        <td>${e.seq}</td>
        <td>${escapeHtml(e.source)}</td>
        <td class="kind">${escapeHtml(e.kind)}</td>
        <td>${escapeHtml(e.testId ?? '')}</td>
        <td>${e.attempt ?? ''}</td>
        <td>${escapeHtml(e.fixtureId ?? '')}</td>
        <td>${e.childPid ?? ''}</td>
        <td class="detail">${escapeHtml(detailFor(e))}</td>
      </tr>`
    )
    .join('');
  els.events.innerHTML = rows || '<tr><td colspan="8" class="detail">No events yet.</td></tr>';
  els.events.parentElement.parentElement.scrollTop = 1e9;
}

function renderSnapshot() {
  const snap = state.snapshot;
  if (!snap) {
    els.tests.innerHTML = '';
    els.fixtures.innerHTML = '';
    return;
  }

  const scenario = snap.scenario;
  const tests = scenario ? scenario.tests.map((t) => t.id) : [];
  const finished = new Map();
  for (const event of snap.events) {
    if (event.kind === 'test_finished') finished.set(event.testId, event);
  }
  els.tests.innerHTML =
    tests
      .map((id) => {
        const done = finished.get(id);
        const attempts = snap.attempts.filter((a) => a.testId === id);
        const last = attempts[attempts.length - 1];
        const status = done ? done.status : last ? last.state : 'queued';
        return `<tr>
          <td>${escapeHtml(id)}</td>
          <td>${badge(status)}</td>
          <td>${attempts.map((a) => `${escapeHtml(a.key)} ${badge(a.state)}`).join(' ')}</td>
          <td>${done ? escapeHtml(done.status) : '<span class="detail">pending</span>'}</td>
        </tr>`;
      })
      .join('') || '<tr><td colspan="4" class="detail">No tests in this scenario.</td></tr>';

  const fixtureInits = snap.audit ? snap.audit.inits : {};
  const fixtureTeardowns = snap.audit ? snap.audit.teardowns : {};
  const users = snap.fixtureUsers || {};
  const fixtureState = inferFixtureState(snap);
  const fixtureRows = scenario ? scenario.fixtures : [];
  els.fixtures.innerHTML =
    fixtureRows
      .map((f) => {
        const st = fixtureState.get(f.id) || 'idle';
        const inits = fixtureInits[f.id] ?? 0;
        const tds = fixtureTeardowns[f.id] ?? 0;
        return `<tr>
          <td>${escapeHtml(f.id)}</td>
          <td>${escapeHtml(f.suite)}</td>
          <td>${escapeHtml((f.deps || []).join(', ') || '—')}</td>
          <td>${badge(st)}</td>
          <td>${users[f.id] ?? 0}</td>
          <td>${inits}</td>
          <td>${tds}</td>
        </tr>`;
      })
      .join('') || '<tr><td colspan="7" class="detail">No suite fixtures in this scenario.</td></tr>';
}

// Derives each suite fixture's lifecycle state from the event stream, which
// is the same source the audit uses to count real init/teardown pairs.
function inferFixtureState(snap) {
  const map = new Map();
  for (const event of snap.events) {
    if (!event.fixtureId || event.fixtureLevel !== 'suite') continue;
    if (event.kind === 'fixture_init_start') map.set(event.fixtureId, 'initializing');
    if (event.kind === 'fixture_init_ok') map.set(event.fixtureId, 'active');
    if (event.kind === 'fixture_init_fail') map.set(event.fixtureId, 'failed');
    if (event.kind === 'fixture_blocked') map.set(event.fixtureId, 'blocked');
    if (event.kind === 'fixture_teardown_start') map.set(event.fixtureId, 'tearing-down');
    if (event.kind === 'fixture_teardown_ok' || event.kind === 'fixture_teardown_fail') map.set(event.fixtureId, 'torn-down');
  }
  return map;
}

function renderAudit() {
  const snap = state.snapshot;
  if (!snap || !snap.audit) return;
  const a = snap.audit;
  els.auditActive.textContent = a.activeProcessCount;
  els.auditKnown.textContent = a.knownProcessCount;
  els.auditInits.textContent = JSON.stringify(a.inits);
  els.auditTeardowns.textContent = JSON.stringify(a.teardowns);
  els.auditLate.textContent = a.lateEvents;
  els.auditUnattributed.textContent = a.unattributedChildEvents;
  els.auditWrongrun.textContent = a.wrongRunEvents;
  els.auditClock.textContent = `${snap.clockNow ?? 0} ms`;

  const problems = [];
  if (a.unattributedChildEvents > 0) problems.push(`${a.unattributedChildEvents} child event(s) not attributable to a spawned process`);
  if (a.wrongRunEvents > 0) problems.push(`${a.wrongRunEvents} event(s) carried the wrong runId`);
  // Every fixture that really initialised must eventually be torn down exactly
  // once; duplicates are a double-teardown bug.
  for (const [fixtureId, count] of Object.entries(a.inits)) {
    const torn = a.teardowns[fixtureId] || 0;
    if (torn > count) problems.push(`${fixtureId} torn down ${torn}× but initialised ${count}×`);
    const done = snap.status === 'finished' || snap.status === 'cancelled';
    if (done && torn < count) problems.push(`${fixtureId} initialised ${count}× but only torn down ${torn}×`);
  }
  const done = snap.status === 'finished' || snap.status === 'cancelled';
  if (done && a.activeProcessCount > 0) problems.push(`${a.activeProcessCount} process(es) still running after the run ended`);
  if (!done && a.activeProcessCount > 1) {
    // At most one test child and one suite host may be alive at a time.
    problems.push(`${a.activeProcessCount} processes alive while a single attempt is in flight`);
  }
  els.problems.innerHTML = problems.map((p) => `<li>${escapeHtml(p)}</li>`).join('');
  if (problems.length === 0) {
    els.auditVerdict.textContent = done ? 'clean' : 'consistent so far';
    els.auditVerdict.className = 'verdict ok';
  } else {
    els.auditVerdict.textContent = `${problems.length} problem(s)`;
    els.auditVerdict.className = 'verdict bad';
  }
}

function renderBanner() {
  const snap = state.snapshot;
  const status = snap ? snap.status : 'idle';
  const cls = snap && snap.paused ? 'paused' : status;
  els.banner.className = `banner ${cls}`;
  els.runState.textContent = snap ? (snap.paused ? `${status} · paused` : status) : 'idle';
  els.runMeta.textContent = snap ? `${snap.runId ?? ''}${snap.manual ? ' · manual clock' : ' · real-time clock'} · ${snap.events.length} events` : 'Choose a scenario and start a run.';

  const running = status === 'running';
  const childPaused = (snap && snap.childPaused && snap.childPaused.length > 0) || false;
  els.start.disabled = running;
  els.pause.disabled = !running || (snap && snap.paused);
  els.resume.disabled = !running || !(snap && (snap.paused || childPaused));
  els.cancel.disabled = !running;
  els.advance.disabled = !running || !snap?.manual;
}

async function refresh() {
  if (!state.runId) return;
  try {
    const snap = await api('GET', `/api/runs/${state.runId}`);
    state.snapshot = snap;
    renderBanner();
    renderSnapshot();
    renderAudit();

    const fresh = await api('GET', `/api/runs/${state.runId}/events?since=${state.lastSeq}`);
    if (fresh.events.length) {
      state.events.push(...fresh.events);
      state.lastSeq = fresh.lastSeq;
      renderEvents();
    }
    if (snap.done) stopPolling();
  } catch (error) {
    els.runMeta.textContent = `polling error: ${error.message}`;
  }
}

function startPolling() {
  stopPolling();
  state.pollTimer = setInterval(refresh, 250);
}

function stopPolling() {
  if (state.pollTimer) clearInterval(state.pollTimer);
  state.pollTimer = null;
}

async function startRun() {
  const scenarioId = els.select.value;
  const clock = els.clock.value;
  state.events = [];
  state.lastSeq = 0;
  state.snapshot = null;
  renderEvents();
  renderSnapshot();
  try {
    const started = await api('POST', '/api/runs', { scenarioId, clock });
    state.runId = started.runId;
    els.runMeta.textContent = `${started.runId} starting…`;
    await refresh();
    startPolling();
  } catch (error) {
    els.runMeta.textContent = `start failed: ${error.message}`;
  }
}

async function control(action, body) {
  if (!state.runId) return;
  try {
    await api('POST', `/api/runs/${state.runId}/${action}`, body || {});
    await refresh();
  } catch (error) {
    els.runMeta.textContent = `${action} failed: ${error.message}`;
  }
}

async function loadScenarios() {
  const data = await api('GET', '/api/scenarios');
  state.scenarios = data.scenarios;
  els.select.innerHTML = state.scenarios.map((s) => `<option value="${escapeHtml(s.id)}">${escapeHtml(s.title || s.id)}</option>`).join('');
}

els.start.addEventListener('click', startRun);
els.pause.addEventListener('click', () => control('pause'));
els.resume.addEventListener('click', () => control('resume'));
els.cancel.addEventListener('click', () => control('cancel'));
els.advance.addEventListener('click', () => control('advance', { ms: Number(els.advanceMs.value) || 500 }));
els.showLate.addEventListener('change', renderEvents);

loadScenarios()
  .then(() => refresh())
  .catch((error) => {
    els.runMeta.textContent = `could not load scenarios: ${error.message}`;
  });
