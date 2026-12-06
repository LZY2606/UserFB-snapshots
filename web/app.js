import {
  PAGE_STATUS, pageModel, queueModel,
  snapshotSequence, CompletionNotifications, deriveCompletion, canAdvance,
  nextEventTime, replayReport,
} from './ui-core.js';

const API = '/api';
let session = new URLSearchParams(location.search).get('session') || 'default';
let state = null;
let paused = false;
let tracker = new CompletionNotifications();
let busy = false;

const $ = (id) => document.getElementById(id);

async function api(path, body) {
  const res = await fetch(API + path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const data = await res.json();
  if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
  return data.state;
}

async function refreshState() {
  state = await api('/state', { session });
  render();
}

async function send(action) {
  if (busy) return;
  clearTransientNotes();
  busy = true;
  setButtonsDisabled();
  try {
    state = await api('/event', { session, event: action });
    render();
  } catch (err) {
    showScriptError(err.message);
  } finally {
    busy = false;
    setButtonsDisabled();
  }
}

function setButtonsDisabled() {
  const canPlay = canAdvance(paused);
  $('btnPlay').disabled = !canPlay || busy;
  $('btnAdvance10').disabled = !canPlay || busy;
  $('btnReplay').disabled = busy;
  $('btnPause').disabled = busy;
}

function showScriptError(msg) {
  const el = $('scriptError');
  el.textContent = msg;
  el.hidden = false;
}

function clearScriptError() {
  $('scriptError').hidden = true;
}

function render() {
  if (!state) return;
  session = state.session;
  $('sessionLabel').textContent = `会话：${session}`;
  $('clock').textContent = `虚拟时钟：${state.clock} ms`;

  renderPage(state.page);
  renderQueue(state.pending);
  renderExecuted(state.executed, state.ignored);
  renderSnapshots(state.snapshots);
  $('btnPause').textContent = paused ? '继续' : '暂停';
  $('btnPause').setAttribute('aria-pressed', paused ? 'true' : 'false');
  $('pauseNote').hidden = !paused;
  setButtonsDisabled();
}

function renderPage(page) {
  const view = pageModel(page);
  const badge = $('pageStatus');
  badge.textContent = view.statusLabel;
  badge.className = `status-badge status-${view.status}`;
  $('pageRequestId').textContent = view.requestId || '（无）';

  const headers = $('pageHeaders');
  headers.replaceChildren();
  if (view.headers.length === 0) {
    headers.append(muted('尚未收到响应头'));
  } else {
    for (const h of view.headers) {
      const li = document.createElement('li');
      li.append(code(h.name), document.createTextNode(': ' + h.value));
      headers.append(li);
    }
  }

  $('pageReceived').textContent = view.empty ? '（尚未收到任何字节）' : view.received;
  $('pageBytes').textContent = view.bytesLabel;

  const chunks = $('pageChunks');
  chunks.replaceChildren();
  if (view.chunks.length === 0) {
    chunks.append(muted('尚无已交付字节块'));
  } else {
    for (const c of view.chunks) {
      const li = document.createElement('li');
      li.append(
        document.createTextNode(`t=${c.time}ms seq=${c.seq} · ${c.bytes} B · `),
        code(c.text),
      );
      chunks.append(li);
    }
  }

  const err = $('pageError');
  err.textContent = view.error ? `错误：${view.error}` : '';
  err.hidden = !view.error;

  // The completion notice is keyed by request id and invalidated when the
  // current request changes. A late complete for an old id never renders here.
  const note = deriveCompletion(state, tracker);
  const notice = $('pageNotice');
  if (note) {
    notice.textContent = `请求 ${note.requestId} 已完成（t=${note.time}ms）。`;
    notice.hidden = false;
  } else {
    notice.hidden = true;
  }
  const stale = $('staleNotice');
  if (view.status === PAGE_STATUS.completed && !notice.hidden) {
    // The completion notice for the current, loading request is showing.
    stale.hidden = true;
  } else if (view.status === PAGE_STATUS.completed) {
    stale.textContent = '当前请求已完成（完成通知已失效或已交付）。';
    stale.hidden = false;
  } else {
    stale.hidden = true;
  }
}

function clearTransientNotes() {
  $('replayNote').hidden = true;
}

function renderQueue(pending) {
  const rows = queueModel(pending);
  const body = $('queueBody');
  body.replaceChildren();
  if (rows.length === 0) {
    const tr = document.createElement('tr');
    const td = document.createElement('td');
    td.colSpan = 7;
    td.className = 'muted';
    td.textContent = '队列为空';
    tr.append(td);
    body.append(tr);
    return;
  }
  for (const ev of rows) {
    const tr = document.createElement('tr');
    tr.dataset.seq = String(ev.seq);
    tr.dataset.time = String(ev.time);
    for (const text of [ev.index, ev.time, ev.seq, ev.kind, ev.request || '—']) {
      const td = document.createElement('td');
      td.textContent = String(text);
      tr.append(td);
    }
    const detail = document.createElement('td');
    detail.textContent = ev.data || ev.reason || '—';
    tr.append(detail);
    const status = document.createElement('td');
    status.textContent = ev.status ? String(ev.status) : '—';
    tr.append(status);
    body.append(tr);
  }
}

function renderExecuted(executed, ignored) {
  const list = $('executedList');
  list.replaceChildren();
  if (!executed || executed.length === 0) {
    list.append(muted('尚未执行任何事件'));
    return;
  }
  for (const ev of executed) {
    const li = document.createElement('li');
    li.className = ev.applied ? 'applied' : 'ignored';
    const tag = ev.applied ? '已应用' : `已忽略（${ev.reason}）`;
    li.append(
      document.createTextNode(`t=${ev.time}ms seq=${ev.seq} ${ev.kind} ${ev.request || ''} · ${tag}`),
    );
    list.append(li);
  }
  for (const ev of ignored ?? []) {
    if (executed.some((e) => e.seq === ev.seq)) continue;
    const li = document.createElement('li');
    li.className = 'ignored';
    li.textContent = `t=${ev.time}ms seq=${ev.seq} ${ev.kind} ${ev.request} · 已忽略（${ev.reason}）`;
    list.append(li);
  }
}

function renderSnapshots(snapshots) {
  const list = $('snapshotList');
  list.replaceChildren();
  const rows = snapshotSequence(snapshots);
  if (rows.length === 0) {
    list.append(muted('尚无快照'));
    return;
  }
  for (const s of rows) {
    const li = document.createElement('li');
    li.dataset.snapshotIndex = String(s.index);
    li.textContent = `#${s.index} t=${s.clock}ms · ${s.statusLabel} · ${s.requestId || '（无）'} · ${s.receivedBytes} B`;
    list.append(li);
  }
}

function muted(text) {
  const li = document.createElement('li');
  li.className = 'muted';
  li.textContent = text;
  return li;
}

function code(text) {
  const el = document.createElement('code');
  el.textContent = text;
  return el;
}

// --- controls -------------------------------------------------------------

$('btnPlay').addEventListener('click', async () => {
  if (!canAdvance(paused) || !state) return;
  const next = nextEventTime(state.pending, state.clock);
  await send({ op: 'advance', time: Math.max(next, state.clock) });
});

$('btnAdvance10').addEventListener('click', async () => {
  if (!canAdvance(paused) || !state) return;
  const target = state.clock + 10;
  await send({ op: 'advance', time: target });
});

$('btnPause').addEventListener('click', () => {
  paused = !paused;
  render();
});

$('btnRefresh').addEventListener('click', async () => {
  // Refreshing the panel only re-reads state; it never advances the clock.
  await refreshState();
});

$('btnReplay').addEventListener('click', async () => {
  const before = state;
  await send({ op: 'replay' });
  if (!state) return;
  // Replay rebuilds the execution log with fresh seq numbers; reset the
  // notification tracker so completion notices from the rebuilt sequence are
  // not skipped by stale cursor state.
  tracker = new CompletionNotifications();
  const report = replayReport(before, state);
  const note = $('replayNote');
  if (report.equal) {
    note.textContent = `重放完成：${report.count} 个界面状态与重放前逐项一致。`;
  } else {
    note.textContent = `重放在第 ${report.index} 个界面状态出现差异。`;
  }
  note.hidden = false;
  render();
});

$('btnLoadSession').addEventListener('click', async () => {
  const next = $('sessionInput').value.trim();
  if (!next) return;
  session = next;
  paused = false;
  tracker = new CompletionNotifications();
  clearScriptError();
  await refreshState();
});

$('btnApplyScript').addEventListener('click', async () => {
  clearScriptError();
  clearTransientNotes();
  let actions;
  try {
    actions = JSON.parse($('scriptInput').value);
  } catch (err) {
    showScriptError('脚本不是合法 JSON：' + err.message);
    return;
  }
  if (!Array.isArray(actions)) {
    showScriptError('脚本必须是动作数组');
    return;
  }
  const inputSession = $('sessionInput').value.trim();
  if (inputSession && inputSession !== session) session = inputSession;
  if (busy) return;
  busy = true;
  setButtonsDisabled();
  try {
    for (const action of actions) {
      state = await api('/event', { session, event: action });
      render();
    }
  } catch (err) {
    showScriptError(err.message);
  } finally {
    busy = false;
    setButtonsDisabled();
  }
});

$('btnNewSession').addEventListener('click', async () => {
  session = `reset-${Date.now()}-${Math.random().toString(36).slice(2, 8)}`;
  $('sessionInput').value = session;
  paused = false;
  tracker = new CompletionNotifications();
  clearScriptError();
  await refreshState();
});

// Phase 1: start r1 and schedule its failure. Applied and advanced first so the
// page actually shows loading -> partial bytes -> failed.
$('btnLoadDemo').addEventListener('click', () => {
  const t = currentClock();
  const demo = [
    { op: 'retry', request: 'demo-r1', events: [
      { time: t + 0, kind: 'headers', request: 'demo-r1', status: 200, headers: { 'content-type': 'text/plain; charset=utf-8' } },
      { time: t + 5, kind: 'chunk', request: 'demo-r1', data: '第一段内容…\n' },
      { time: t + 10, kind: 'chunk', request: 'demo-r1', data: '第二段内容…\n' },
      { time: t + 15, kind: 'disconnect', request: 'demo-r1', reason: '模拟网络断开' },
    ]},
  ];
  $('scriptInput').value = JSON.stringify(demo, null, 2);
  clearScriptError();
});

// Phase 2: retry as r2 and schedule r1's completion to arrive *late* (after
// r2 is current). It must be ignored instead of marking the retry successful.
$('btnLoadRetry').addEventListener('click', () => {
  const t = currentClock();
  const retry = [
    { op: 'retry', request: 'demo-r2', events: [
      { time: t + 5, kind: 'headers', request: 'demo-r2', status: 200, headers: { 'content-type': 'text/plain; charset=utf-8' } },
      { time: t + 10, kind: 'chunk', request: 'demo-r2', data: '重试后的内容…\n' },
      { time: t + 20, kind: 'complete', request: 'demo-r2' },
    ]},
    { op: 'schedule', events: [
      { time: t + 6, kind: 'complete', request: 'demo-r1' },
    ]},
  ];
  $('scriptInput').value = JSON.stringify(retry, null, 2);
  clearScriptError();
});

function currentClock() {
  return state ? state.clock : 0;
}
  $('scriptInput').value = JSON.stringify(demo, null, 2);
  clearScriptError();
});

// --- boot ----------------------------------------------------------------

(async function boot() {
  $('sessionInput').value = session;
  try {
    await refreshState();
  } catch (err) {
    showScriptError('无法连接本地演练器：' + err.message);
  }
})();
