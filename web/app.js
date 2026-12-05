// Browser UI for the offline application-network fault drill.
//
// The page never simulates transport on its own: every byte, timestamp and
// state change shown here comes from the virtual network owned by the Go
// session. The panel only sends user intents and renders the returned state.

const POLL_MS = 220;

let sessionId = null;
let latest = null;
let sequenceBase = []; // original state sequence, kept for the replay verdict
let busy = false;
let pollTimer = null;
let lastRenderedSteps = 0;
let lastClock = 0;

const el = (id) => document.getElementById(id);

async function api(path, options = {}) {
  const res = await fetch(path, {
    headers: { 'Content-Type': 'application/json' },
    ...options,
  });
  let body = null;
  try {
    body = await res.json();
  } catch {
    body = null;
  }
  if (!res.ok || !body || body.ok === false) {
    throw new Error((body && body.error) || `HTTP ${res.status}`);
  }
  return body;
}

async function ensureSession() {
  const stored = sessionStorage.getItem('faultlab.session');
  if (stored) {
    try {
      const body = await api(`/api/sessions/${encodeURIComponent(stored)}`, { method: 'GET' });
      sessionId = body.state.id;
      sequenceBase = body.state.sequence;
      render(body.state);
      return;
    } catch {
      sessionStorage.removeItem('faultlab.session');
    }
  }
  await newSession();
}

async function newSession(script) {
  const body = await api('/api/sessions', {
    method: 'POST',
    body: JSON.stringify(script ? { script } : {}),
  });
  sessionId = body.id;
  sessionStorage.setItem('faultlab.session', sessionId);
  sequenceBase = body.state.sequence;
  render(body.state);
  toast('已创建独立会话 ' + sessionId.slice(0, 8), 'ok');
}

async function send(action) {
  if (!sessionId) return;
  const beforeSteps = lastRenderedSteps;
  const beforeClock = lastClock;
  const body = await api(`/api/sessions/${encodeURIComponent(sessionId)}/action`, {
    method: 'POST',
    body: JSON.stringify(action),
  });
  render(body.state);
  if (
    action.action === 'advance' &&
    body.state.sequence.length === beforeSteps &&
    body.state.clock === beforeClock
  ) {
    toast('没有到期事件；时钟未推进', 'error');
  }
  return body;
}

function render(state) {
  latest = state;
  lastRenderedSteps = state.sequence.length;
  lastClock = state.clock;
  el('clock').textContent = state.clock;
  el('page-status').textContent = state.pageStatus;
  el('page-status').dataset.status = state.pageStatus;
  el('current-request').textContent = state.currentRequest || '—';

  const current = state.requests.find((r) => r.id === state.currentRequest) || null;
  const received = current ? current.received : '';
  el('confirmed-bytes').textContent = current ? current.confirmedBytes : 0;
  el('received-payload').textContent = received.length ? received : '（尚无可显示的内容）';
  el('received-payload').dataset.empty = received.length ? 'no' : 'yes';

  const headers = current && current.headersReceived ? current.headers : {};
  const keys = Object.keys(headers || {});
  el('response-headers').textContent = keys.length
    ? keys.map((k) => `${k}: ${headers[k]}`).join('\n')
    : '（尚未收到响应头）';

  const errorEl = el('error-text');
  if (current && current.error) {
    errorEl.hidden = false;
    errorEl.textContent = current.error;
  } else {
    errorEl.hidden = true;
    errorEl.textContent = '';
  }

  el('btn-start').disabled = state.pageStatus === 'loading';
  el('btn-cancel').disabled = !(current && current.status === 'loading');
  el('btn-retry').disabled = !(
    current && (current.status === 'failed' || current.status === 'cancelled')
  );
  el('btn-pause').textContent = state.paused ? '恢复时钟' : '暂停时钟';
  el('btn-advance').disabled = state.paused;
  el('btn-advance10').disabled = state.paused;
  el('btn-jump').disabled = state.paused;
  el('pause-badge').textContent = state.paused ? '已暂停' : '运行中';
  el('pause-badge').dataset.status = state.paused ? 'paused' : 'running';

  const nextDue = state.queue.length ? state.queue[0].time : null;
  el('next-due').textContent = nextDue === null ? '—（队列为空）' : `${nextDue} ms`;
  const executed = state.sequence.length ? state.sequence[state.sequence.length - 1].executed : 0;
  el('last-advance').textContent = `${executed} 个事件，时钟 ${state.clock} ms`;
  const jump = el('jump-to');
  if (jump.dataset.touched !== 'yes') {
    jump.value = nextDue === null ? state.clock : nextDue;
  }

  if (el('session-label')) {
    el('session-label').textContent = sessionId ? '会话 ' + sessionId.slice(0, 8) : '';
  }
  renderQueue(state.queue);
  renderRequests(state.requests);
  renderReceipts(state.receipts, state.stale);
  renderSequence(state.sequence);
}

function renderQueue(queue) {
  const tbody = el('queue-table').querySelector('tbody');
  tbody.replaceChildren();
  if (!queue.length) {
    const row = document.createElement('tr');
    const cell = document.createElement('td');
    cell.colSpan = 5;
    cell.className = 'queue-empty';
    cell.textContent = '队列为空';
    row.append(cell);
    tbody.append(row);
    return;
  }
  for (const ev of queue) {
    const row = document.createElement('tr');
    for (const text of [ev.time, ev.seq, ev.kind, ev.requestId || '—', ev.owned ? '是' : '否（取消不撤销）']) {
      const cell = document.createElement('td');
      cell.textContent = String(text);
      row.append(cell);
    }
    tbody.append(row);
  }
}

function renderRequests(requests) {
  const tbody = el('requests-table').querySelector('tbody');
  tbody.replaceChildren();
  if (!requests.length) {
    const row = document.createElement('tr');
    const cell = document.createElement('td');
    cell.colSpan = 4;
    cell.className = 'queue-empty';
    cell.textContent = '尚无请求';
    row.append(cell);
    tbody.append(row);
    return;
  }
  for (const req of requests) {
    const row = document.createElement('tr');
    for (const [text, cls] of [
      [req.id, ''],
      [req.status, ''],
      [String(req.confirmedBytes), ''],
      [req.received || '—', 'content'],
    ]) {
      const cell = document.createElement('td');
      cell.textContent = text;
      if (cls) cell.className = cls;
      row.append(cell);
    }
    tbody.append(row);
  }
}

function renderReceipts(receipts, stale) {
  const list = el('receipts-list');
  list.replaceChildren();
  const items = [];
  for (const r of receipts) {
    const li = document.createElement('li');
    li.className = r.outcome;
    li.textContent = `${r.time} ms · seq ${r.seq} · ${r.kind} ${r.requestId} → ${r.outcome}${r.detail ? ' (' + r.detail + ')' : ''}`;
    items.push(li);
  }
  for (const s of stale) {
    const li = document.createElement('li');
    li.className = 'stale';
    li.textContent = `${s.time} ms · seq ${s.seq} · ${s.requestId} 晚到完成被忽略：${s.reason}（当前请求 ${s.currentRequest}）`;
    items.push(li);
  }
  items.sort((a, b) => a.textContent.localeCompare(b.textContent));
  for (const li of items) list.append(li);
}

function renderSequence(sequence) {
  const list = el('sequence-list');
  list.replaceChildren();
  sequence.forEach((snap, index) => {
    const li = document.createElement('li');
    li.textContent =
      `#${snap.step} @${snap.clock}ms ${snap.pageStatus} ` +
      `${snap.currentRequest || '-'} bytes=${snap.confirmedBytes} pending=${snap.pending} stale=${snap.staleCompletions}`;
    if (index === sequence.length - 1) li.className = 'current';
    list.append(li);
  });
  if (sequence.length) list.lastChild.scrollIntoView({ block: 'nearest' });
}

function toast(message, tone = '') {
  const t = el('toast');
  t.textContent = message;
  t.dataset.tone = tone;
  t.hidden = false;
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => {
    t.hidden = true;
  }, 2600);
}

async function guarded(fn) {
  if (busy) return;
  busy = true;
  try {
    await fn();
  } catch (err) {
    toast(err.message, 'error');
  } finally {
    busy = false;
  }
}

function wire() {
  el('btn-start').addEventListener('click', () => guarded(() => send({ action: 'start' })));
  el('btn-cancel').addEventListener('click', () => guarded(() => send({ action: 'cancel' })));
  el('btn-retry').addEventListener('click', () => guarded(() => send({ action: 'retry' })));
  el('btn-advance').addEventListener('click', () => guarded(() => send({ action: 'advance' })));
  el('btn-advance10').addEventListener('click', () => guarded(() => send({ action: 'advance', by: 10 })));
  el('btn-jump').addEventListener('click', () => {
    const to = Number(el('jump-to').value);
    guarded(() => send({ action: 'advance', to: Number.isFinite(to) ? to : latest.clock }));
  });
  el('btn-pause').addEventListener('click', () =>
    guarded(() => send({ action: 'pause', paused: !latest.paused }))
  );
  el('btn-late').addEventListener('click', () =>
    guarded(() => {
      const target = latest.requests.find((r) => r.status !== 'loading');
      if (!target) throw new Error('先让某个请求失败或取消，再注入旧请求晚到完成');
      return send({ action: 'late-complete', request: target.id });
    })
  );
  el('btn-replay').addEventListener('click', () =>
    guarded(async () => {
      const body = await send({ action: 'replay' });
      const rep = body.replay;
      window.__lastReplay = rep;
      // The live state now shows the replayed sequence; the verdict compares it
      // against the original sequence the Go session recorded.
      const list = el('sequence-list');
      const banner = document.createElement('li');
      banner.className = rep.identical ? 'ok' : 'stale';
      banner.textContent = rep.identical
        ? `重放 ${rep.replayed.length} 步，与原序列完全一致`
        : `重放不一致：原 ${rep.original.length} 步，重放 ${rep.replayed.length} 步`;
      list.prepend(banner);
      if (!rep.identical) toast('重放序列不一致', 'error');
    })
  );
  el('btn-new-session').addEventListener('click', () =>
    guarded(() => newSession())
  );
  el('btn-load-default').addEventListener('click', () =>
    guarded(() => loadDefaultScript())
  );
  el('btn-apply-script').addEventListener('click', () =>
    guarded(async () => {
      let parsed;
      try {
        parsed = JSON.parse(el('script-editor').value);
      } catch (err) {
        throw new Error('脚本不是合法 JSON：' + err.message);
      }
      await newSession(parsed);
      el('script-editor').dataset.touched = 'yes';
    })
  );
  el('jump-to').addEventListener('input', (e) => {
    e.target.dataset.touched = 'yes';
  });
  el('btn-advance').title = '只执行已到期事件；同一时间按 (time, seq) 顺序';
}

async function poll() {
  // Polling only re-reads state; it never advances the clock or delivers bytes.
  // Background tabs are not polled at all.
  if (busy || !sessionId || document.visibilityState !== 'visible') return;
  try {
    const body = await api(`/api/sessions/${encodeURIComponent(sessionId)}`, { method: 'GET' });
    render(body.state);
  } catch (err) {
    // A vanished session is recreated on the next explicit action.
    if (String(err.message).includes('unknown session')) {
      sessionStorage.removeItem('faultlab.session');
    }
  }
}

async function loadDefaultScript() {
  const body = await api('/api/script', { method: 'GET' });
  el('script-editor').value = JSON.stringify(body.script, null, 2);
}

window.addEventListener('load', () => {
  wire();
  ensureSession().catch((err) => toast(err.message, 'error'));
  loadDefaultScript().catch((err) => toast(err.message, 'error'));
  pollTimer = setInterval(poll, POLL_MS);
});

window.addEventListener('beforeunload', () => clearInterval(pollTimer));

// Expose a tiny read-only snapshot for the browser demo steps in the docs.
window.faultlabSnapshot = () => ({
  session: sessionId,
  clock: latest ? latest.clock : null,
  pageStatus: latest ? latest.pageStatus : null,
  currentRequest: latest ? latest.currentRequest : null,
  confirmedBytes: latest ? latest.requests.find((r) => r.id === latest.currentRequest)?.confirmedBytes ?? 0 : 0,
  received: latest ? latest.requests.find((r) => r.id === latest.currentRequest)?.received ?? '' : '',
  sequenceLength: latest ? latest.sequence.length : 0,
});
