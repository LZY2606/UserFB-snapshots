// Browser UI. Pure DOM; no system-native dialogs (no alert/confirm/prompt).
// Every action is an HTTP event to the local server, which owns ordering and
// the single arbitration sequence.

const WIN_SLOTS = [
  {id: 'A', label: '应用窗口 A'},
  {id: 'B', label: '应用窗口 B'},
];

const localDrafts = new Map(); // requestId -> unsent text
let state = null;
let stateSig = '';
let demos = [];
let demo = null; // active demo object
let stepIndex = 0;
let running = false;
let runTimer = null;
let busy = false;

const $ = (sel, root = document) => root.querySelector(sel);
const esc = (s) =>
  String(s).replace(/[&<>"']/g, (ch) => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[ch]));

async function api(path, options = {}) {
  const res = await fetch(path, {
    headers: options.body ? {'content-type': 'application/json'} : undefined,
    method: options.method || (options.body ? 'POST' : 'GET'),
    body: options.body ? JSON.stringify(options.body) : undefined,
  });
  const data = await res.json();
  if (!res.ok) throw new Error(data?.error || `HTTP ${res.status}`);
  return data;
}

function setStatus(text, kind = '') {
  const el = $('#status');
  el.textContent = text;
  el.className = `status ${kind}`;
}

function applyState(next) {
  state = next;
  const sig = JSON.stringify(next);
  if (sig === stateSig) return;
  stateSig = sig;
  render();
}

async function refresh() {
  try {
    const snap = await api('/api/state');
    applyState(snap);
    setStatus(`已同步 · seq ${snap.seq}`, 'ok');
  } catch (err) {
    setStatus(`同步失败：${err.message}`, 'err');
  }
}

async function sendEvent(event, opts = {}) {
  try {
    const data = await api('/api/event', {body: {event}});
    applyState(data.state);
    if (data.result?.outcome === 'ignored') {
      flash(`事件被忽略：${data.result.reason}`);
    } else if (data.result?.outcome === 'rejected-cycle') {
      flash(`拒绝等待：${data.result.message}`);
    }
    return data;
  } catch (err) {
    flash(`操作失败：${err.message}`);
    throw err;
  }
}

function flash(text) {
  setStatus(text, '');
  clearTimeout(flash.t);
  flash.t = setTimeout(() => {
    if (state) setStatus(`已同步 · seq ${state.seq}`, 'ok');
  }, 4500);
}

// Send any locally edited but unsubmitted drafts before a meaningful action,
// so the server ordering reflects typed input first.
async function flushDrafts() {
  if (!state) return;
  const pending = [...localDrafts.entries()];
  localDrafts.clear();
  for (const [id, value] of pending) {
    const req = state.requests.find((r) => r.id === id);
    if (!req || req.settled || req.draft === value) continue;
    await sendEvent({type: 'input', requestId: id, value});
  }
}

// ---------------------------------------------------------------- rendering

function requestById(id) {
  return state?.requests.find((r) => r.id === id) || null;
}

function topRequests(windowId) {
  return state.requests.filter((r) => r.window === windowId && r.parent == null);
}

function childRequests(id) {
  return state.requests.filter((r) => r.parent === id);
}

function windowState(id) {
  return state.windows.find((w) => w.id === id) || null;
}

function render() {
  $('#seq').textContent = state.seq;
  const selects = new Map();
  for (const sel of document.querySelectorAll('select[id]')) selects.set(sel.id, sel.value);
  renderWindows();
  for (const [id, value] of selects) {
    const sel = document.getElementById(id);
    if (sel && [...sel.options].some((o) => o.value === value)) sel.value = value;
  }
  renderGraph();
  renderEvents();
  renderDemo();
  if ($('#inspect-id').value) renderInspect($('#inspect-id').value);
}

function renderWindows() {
  const host = $('#windows');
  const focus = captureFocus();
  host.innerHTML = '';
  for (const slot of WIN_SLOTS) {
    host.appendChild(renderWindow(slot));
  }
  restoreFocus(focus);
}

function captureFocus() {
  const el = document.activeElement;
  if (!el || !el.id || !['INPUT', 'SELECT'].includes(el.tagName)) return null;
  return {id: el.id, start: el.selectionStart, end: el.selectionEnd};
}

function restoreFocus(focus) {
  if (!focus) return;
  const el = document.getElementById(focus.id);
  if (!el) return;
  el.focus({preventScroll: true});
  try {
    if (focus.start != null && el.setSelectionRange) el.setSelectionRange(focus.start, focus.end);
  } catch {
    /* select elements */
  }
}

function renderWindow(slot) {
  const win = windowState(slot.id);
  const open = !!win?.open;
  const wrap = document.createElement('section');
  wrap.className = `window ${open ? '' : 'closed'}`;
  wrap.id = `window-${slot.id}`;

  // Closed windows keep their (now settled) requests visible as read-only
  // evidence of what the close cancelled.
  const top = topRequests(slot.id);
  const activeId = win?.queue?.[0] || null;

  wrap.innerHTML = `
    <div class="window-head">
      <div class="window-lights"><span class="light"></span><span class="light"></span><span class="light"></span></div>
      <div class="window-title">${esc(slot.label)} <span class="muted">${open ? '' : '（已关闭）'}</span></div>
      ${open
        ? `<button class="ghost window-close" id="close-win-${slot.id}">关闭窗口</button>`
        : `<button class="ghost" id="open-win-${slot.id}">打开窗口</button>`}
    </div>
    <div class="window-body">
      <div class="queue">
        <div class="queue-label">请求队列（窗口内串行 FIFO）</div>
        <div class="queue-list" id="queue-${slot.id}"></div>
      </div>
      <div class="dialogs" id="dialogs-${slot.id}"></div>
      ${open ? renderCreateControls(slot.id) : '<div class="graph-empty">窗口已关闭，所有归其所有的请求已被取消；其他窗口的等待者收到 dependency-cancelled。</div>'}
    </div>`;

  const queueEl = wrap.querySelector(`#queue-${slot.id}`);
  if (!top.length) {
    queueEl.innerHTML = '<span class="graph-empty">（空）</span>';
  }
  for (const req of top) {
    const chip = document.createElement('span');
    chip.className = `chip ${req.id === activeId && !req.settled ? 'active' : ''} ${req.settled ? 'settled' : ''}`;
    chip.id = `queuechip-${req.id}`;
    chip.textContent = `${req.id}${req.settled ? ` · ${req.status}` : req.id === activeId ? ' · 处理中' : ' · 排队'}`;
    queueEl.appendChild(chip);
  }

  const dialogs = wrap.querySelector(`#dialogs-${slot.id}`);
  if (!top.length) {
    dialogs.innerHTML = open
      ? '<div class="graph-empty">此窗口暂无确认请求。用下方按钮新建，或用演示生成。</div>'
      : '<div class="graph-empty">窗口已关闭。</div>';
  }
  for (const req of top) dialogs.appendChild(renderDialog(req, 0));
  return wrap;
}

function renderCreateControls(windowId) {
  const candidates = state.requests.filter(
    (r) => r.window === windowId && !r.settled && r.state !== 'queued',
  );
  const opts = ['<option value="">独立请求（窗口 FIFO）</option>']
    .concat(candidates.map((r) => `<option value="${esc(r.id)}">作为 ${esc(r.id)} 的显式子框</option>`))
    .join('');
  return `
    <div class="create-row" style="display:flex;gap:8px;align-items:center;flex-wrap:wrap">
      <select id="parent-for-${windowId}">${opts}</select>
      <button class="ghost" id="new-req-${windowId}">新建请求</button>
      <span class="muted">父请求只在显式声明时才允许嵌套</span>
    </div>`;
}

function stateBadge(req) {
  if (req.settled) return `<span class="badge state-settled">${esc(req.status)}</span>`;
  return `<span class="badge state-${esc(req.state)}">${esc(req.state)}</span>`;
}

function renderDialog(req, depth) {
  const card = document.createElement('article');
  const cls = ['dialog'];
  if (req.parent != null) cls.push('child');
  cls.push(req.state === 'settled' ? 'settled' : req.state);
  card.className = cls.join(' ');
  card.id = `req-${req.id}`;
  card.dataset.req = req.id;

  const isWaiting = req.state === 'waiting';
  const hasChild = state.requests.some((r) => r.parent === req.id && !r.settled);
  const canAct = !req.settled && !isWaiting && !hasChild && req.state !== 'queued';

  const badges = [
    `<span class="badge">${esc(req.id)}</span>`,
    req.parent != null ? `<span class="badge parent">子框 · 父 ${esc(req.parent)}</span>` : '',
    stateBadge(req),
    req.waitOn ? `<span class="badge state-waiting">等待 ${esc(req.waitOn)}</span>` : '',
  ].join('');

  const title = `<div class="dialog-head"><span class="dialog-title">${esc(req.title)}</span>${badges}</div>`;
  const body = req.body ? `<div class="dialog-body">${esc(req.body)}</div>` : '';

  let hint = '';
  if (isWaiting) hint = `<div class="hint">正在等待 ${esc(req.waitOn)} 完成；等待中的点击不会生效。</div>`;
  if (hasChild) hint += `<div class="hint">有打开的子对话框，父框须等子框交回结果后才能继续。</div>`;
  if (req.state === 'queued') hint += `<div class="hint">同一窗口内还有请求在前，按到达顺序排队。</div>`;
  if (req.settled) {
    hint += `<div class="hint">终态：<span class="result-${esc(req.status)}">${esc(req.status)}</span> · ${esc(req.reason)} · seq ${req.resultSeq} · 完成次数 ${req.completed}</div>`;
  }
  if (req.lastChildResult) {
    hint += `<div class="dialog-meta"><span>上次子框交回：<span class="mono">${esc(req.lastChildResult.requestId)} → ${esc(req.lastChildResult.status)} / ${esc(req.lastChildResult.reason)}</span></span></div>`;
  }

  const editable = !req.settled;
  const draft = localDrafts.has(req.id) ? localDrafts.get(req.id) : req.draft;
  const input = `
    <div class="dialog-input">
      <input id="input-${esc(req.id)}" data-input-for="${esc(req.id)}"
        value="${esc(draft)}" placeholder="输入内容（不点击不会提交）"
        ${editable ? '' : 'disabled'} autocomplete="off" />
    </div>`;

  const actions = [];
  if (req.settled) {
    actions.push(`<button class="ghost" id="late-confirm-${esc(req.id)}" data-act="late-confirm">迟到确认点击（应被忽略）</button>`);
    actions.push(`<button class="ghost" id="late-cancel-${esc(req.id)}" data-act="late-cancel">迟到取消点击（应被忽略）</button>`);
  } else {
    actions.push(`<button class="okbtn" id="confirm-${esc(req.id)}" data-act="confirm" ${canAct ? '' : 'disabled'}>确认</button>`);
    actions.push(`<button class="danger" id="cancel-${esc(req.id)}" data-act="cancel" ${canAct ? '' : 'disabled'}>取消</button>`);
    actions.push(`<button class="ghost" id="help-${esc(req.id)}" data-act="help" ${req.state === 'queued' ? 'disabled' : ''}>帮助（开子框）</button>`);
    actions.push(`<button class="ghost" id="timeout-${esc(req.id)}" data-act="timeout" ${canAct ? '' : 'disabled'}>模拟超时</button>`);
    if (req.state === 'active' && !req.waitOn) {
      const targets = state.requests.filter((r) => !r.settled && r.id !== req.id);
      const opts = targets.map((r) => `<option value="${esc(r.id)}">${esc(r.id)}（窗口 ${esc(r.window)}）</option>`).join('');
      actions.push(`
        <span class="waitctl">
          <select id="waitto-${esc(req.id)}">${opts || '<option value="">无可等待请求</option>'}</select>
          <button class="ghost" id="wait-${esc(req.id)}" data-act="wait" ${targets.length ? '' : 'disabled'}>登记等待</button>
        </span>`);
    }
  }

  const meta = `
    <div class="dialog-meta">
      <span>draft: <span class="mono">${esc(JSON.stringify(req.draft))}</span></span>
      ${req.value != null ? `<span>confirmed value: <span class="mono">${esc(JSON.stringify(req.value))}</span></span>` : ''}
      ${req.ignored.length ? `<span>忽略事件: <span class="mono">${req.ignored.map((x) => `${esc(x.type)}@${x.seq}`).join(', ')}</span></span>` : ''}
    </div>`;

  card.innerHTML = `${title}${body}${hint}${input}<div class="dialog-actions">${actions.join('')}</div>${meta}`;

  // Nested explicit children render inside the parent.
  for (const child of childRequests(req.id)) {
    card.appendChild(renderDialog(child, depth + 1));
  }
  return card;
}

function renderGraph() {
  const host = $('#graph');
  const edges = state.edges || [];
  if (!edges.length) {
    host.innerHTML = '<div class="graph-empty">暂无等待边（等待边以请求 ID 建立）。</div>';
  } else {
    host.innerHTML = edges
      .map((e) => {
        const from = requestById(e.from);
        const to = requestById(e.to);
        return `<div class="edge" data-edge="${esc(e.from)}-${esc(e.to)}">
          <span class="edge-node win-${esc(from?.window || '?')}">${esc(e.from)}</span>
          <span class="edge-arrow">→</span>
          <span class="edge-node win-${esc(to?.window || '?')}">${esc(e.to)}</span>
          <span class="muted">窗口 ${esc(from?.window || '?')} 等 窗口 ${esc(to?.window || '?')}</span>
        </div>`;
      })
      .join('');
  }
  const cycleEl = $('#cycle');
  const lc = state.lastCycle;
  if (lc) {
    const open = state.requests.filter((r) => !r.settled).length;
    cycleEl.innerHTML = `
      <div class="cycle-bad" id="cycle-report">
        <div><strong>拒绝新增等待 ${esc(lc.from)}→${esc(lc.to)}</strong> · seq ${lc.seq}</div>
        <div class="cycle-path" id="cycle-path">${esc(lc.cycle.join('→'))}</div>
        <div>${esc(lc.message)}</div>
        <div class="muted">原请求仍保留（未结束 ${open} 个），对话框与已输入内容未被清空。</div>
      </div>`;
  } else {
    cycleEl.innerHTML = '';
  }
}

function outcomeClass(entry) {
  if (entry.outcome === 'ignored') return 'ignored';
  if (entry.outcome === 'rejected-cycle' || entry.outcome === 'rejected') return 'rejected';
  if (entry.type === 'settle' || entry.type === 'child-return' || entry.type === 'wait-resolved') return 'settle';
  return '';
}

function renderEvents() {
  const host = $('#events');
  const entries = [...state.eventLog].reverse().slice(0, 80);
  host.innerHTML = entries
    .map(
      (e) => `<li class="ev ${outcomeClass(e)}" id="ev-${e.seq}">
        <span class="ev-seq">#${e.seq}</span>
        <span>
          <span class="ev-kind">${esc(e.type)}${e.requestId ? ' · ' + esc(e.requestId) : ''}</span>
          <span class="badge">${esc(e.outcome)}</span>
          ${e.detail ? `<pre>${esc(e.detail)}</pre>` : ''}
          ${e.cycle ? `<pre>环路: ${esc(e.cycle.join('→'))}</pre>` : ''}
        </span>
      </li>`,
    )
    .join('');
}

function renderInspect(id) {
  const req = requestById(id);
  const out = $('#inspect-out');
  if (!req) {
    out.textContent = `没有请求 ${id}`;
    return;
  }
  out.textContent = JSON.stringify(req, null, 2);
}

// ------------------------------------------------------------------- demos

function renderDemos() {
  const host = $('#demo-buttons');
  host.innerHTML = '';
  for (const d of demos) {
    const btn = document.createElement('button');
    btn.className = `demo-btn ${demo?.name === d.name ? 'active' : ''}`;
    btn.id = `demo-${d.name}`;
    btn.innerHTML = `<strong>${esc(d.title)}</strong><small>${esc(d.name)} · ${d.stepCount} 步</small>`;
    btn.addEventListener('click', () => selectDemo(d.name));
    host.appendChild(btn);
  }
}

function renderDemo() {
  renderDemos();
  const runBtn = $('#btn-run');
  const stepBtn = $('#btn-step');
  const stopBtn = $('#btn-stop');
  const progress = $('#demo-progress');
  if (!demo) {
    stepBtn.disabled = true;
    runBtn.disabled = true;
    stopBtn.disabled = true;
    progress.textContent = '';
    return;
  }
  const done = stepIndex >= demo.steps.length;
  stepBtn.disabled = done || running;
  runBtn.disabled = done || running;
  stopBtn.disabled = !running;
  const last = stepIndex > 0 ? demo.steps[stepIndex - 1] : null;
  progress.textContent = `第 ${Math.min(stepIndex, demo.steps.length)}/${demo.steps.length} 步${last ? ' · 刚执行：' + last.note : ''}`;
  $('#demo-desc').textContent = `${demo.title}：${demo.description}`;
}

async function selectDemo(name) {
  stopRun();
  try {
    const data = await api('/api/demo', {body: {name}});
    // Load the same controllable step list, and reset the live host so the
    // replay starts from a known state.
    await api('/api/reset', {body: {}});
    demo = {name: data.name, title: data.title, description: data.description, steps: data.steps};
    stepIndex = 0;
    localDrafts.clear();
    stateSig = '';
    await refresh();
    renderDemo();
    setStatus(`已载入演示「${demo.title}」，状态已重置`, 'ok');
  } catch (err) {
    setStatus(`载入演示失败：${err.message}`, 'err');
  }
}

async function applyStep() {
  if (!demo || busy) return;
  if (stepIndex >= demo.steps.length) return;
  busy = true;
  const step = demo.steps[stepIndex];
  try {
    await sendEvent(step.event);
    stepIndex += 1;
    renderDemo();
    flash(`第 ${stepIndex} 步：${step.note}`);
  } catch {
    stopRun();
  } finally {
    busy = false;
  }
}

function stopRun() {
  running = false;
  if (runTimer) clearInterval(runTimer);
  runTimer = null;
  renderDemo();
}

async function runRemaining() {
  if (!demo) return;
  if (stepIndex >= demo.steps.length) return;
  running = true;
  renderDemo();
  const delay = Number($('#speed').value) || 650;
  const tick = async () => {
    if (!running) return;
    if (stepIndex >= demo.steps.length) {
      stopRun();
      setStatus('演示回放完成', 'ok');
      return;
    }
    await applyStep();
  };
  await tick();
  if (!running || stepIndex >= demo.steps.length) {
    stopRun();
    return;
  }
  runTimer = setInterval(tick, Math.max(300, delay));
}

// ------------------------------------------------------------------ actions

function findReq(id) {
  return state.requests.find((r) => r.id === id);
}

function bindActions() {
  document.addEventListener('click', async (ev) => {
    const btn = ev.target.closest('button');
    if (!btn || btn.disabled) return;
    const id = btn.id;

    if (id === 'btn-reset') {
      stopRun();
      demo = null;
      stepIndex = 0;
      localDrafts.clear();
      stateSig = '';
      await api('/api/reset', {body: {}});
      await refresh();
      setStatus('已重置', 'ok');
      return;
    }
    if (id === 'btn-step') {
      await applyStep();
      return;
    }
    if (id === 'btn-run') {
      await runRemaining();
      return;
    }
    if (id === 'btn-stop') {
      stopRun();
      return;
    }
    if (id === 'btn-inspect') {
      renderInspect($('#inspect-id').value.trim());
      return;
    }
    if (id.startsWith('close-win-')) {
      const win = id.slice('close-win-'.length);
      await flushDrafts();
      await sendEvent({type: 'window-close', window: win});
      return;
    }
    if (id.startsWith('open-win-')) {
      const win = id.slice('open-win-'.length);
      await sendEvent({type: 'window-open', id: win, label: WIN_SLOTS.find((s) => s.id === win)?.label || win});
      return;
    }
    if (id.startsWith('new-req-')) {
      const win = id.slice('new-req-'.length);
      const parent = $(`#parent-for-${win}`)?.value || null;
      const next = nextManualId(win);
      await flushDrafts();
      await sendEvent({
        type: 'request-create',
        requestId: next,
        window: win,
        parent,
        title: parent ? `手动子框 ${next}` : `手动请求 ${next}`,
        body: parent ? `显式声明父请求 ${parent}` : '窗口内按到达顺序串行处理。',
        value: '',
      });
      return;
    }

    const m = id.match(/^confirm-(.+)$/) || id.match(/^cancel-(.+)$/);
    if (m && (id.startsWith('confirm-') || id.startsWith('cancel-'))) {
      const reqId = m[1];
      const kind = id.startsWith('confirm-') ? 'confirm' : 'cancel';
      await flushDrafts();
      await sendEvent({type: 'click', requestId: reqId, kind});
      return;
    }
    if (id.startsWith('late-confirm-') || id.startsWith('late-cancel-')) {
      const reqId = id.replace(/^late-confirm-|^late-cancel-/, '');
      const kind = id.startsWith('late-confirm-') ? 'confirm' : 'cancel';
      await sendEvent({type: 'click', requestId: reqId, kind});
      return;
    }
    if (id.startsWith('help-')) {
      const reqId = id.slice('help-'.length);
      const next = `${reqId}-help${state.requests.filter((r) => r.parent === reqId).length}`;
      await flushDrafts();
      await sendEvent({
        type: 'request-create',
        requestId: next,
        window: findReq(reqId)?.window,
        parent: reqId,
        title: `帮助：${reqId} 的说明`,
        body: `这是 ${reqId} 显式声明的子对话框；关闭后结果交回父框。`,
      });
      return;
    }
    if (id.startsWith('timeout-')) {
      const reqId = id.slice('timeout-'.length);
      await flushDrafts();
      await sendEvent({type: 'timeout', requestId: reqId});
      return;
    }
    if (id.startsWith('wait-')) {
      const reqId = id.slice('wait-'.length);
      const to = $(`#waitto-${CSS.escape(reqId)}`)?.value;
      if (!to) return;
      await flushDrafts();
      await sendEvent({type: 'wait', from: reqId, to});
      return;
    }
  });

  document.addEventListener('input', (ev) => {
    const input = ev.target.closest('input[data-input-for]');
    if (!input) return;
    localDrafts.set(input.dataset.inputFor, input.value);
  });

  document.addEventListener('focusin', (ev) => {
    const input = ev.target.closest('input[data-input-for]');
    if (!input) return;
    const reqId = input.dataset.inputFor;
    if (!localDrafts.has(reqId)) localDrafts.set(reqId, input.value);
  });

  document.addEventListener('change', async (ev) => {
    const input = ev.target.closest('input[data-input-for]');
    if (input) {
      localDrafts.set(input.dataset.inputFor, input.value);
      await flushDrafts();
    }
  });

  document.addEventListener('keydown', async (ev) => {
    if (ev.key === 'Enter' && ev.target.closest('input[data-input-for]')) {
      ev.target.dispatchEvent(new Event('change', {bubbles: true}));
    }
  });
}

function nextManualId(windowId) {
  const used = new Set(state.requests.map((r) => r.id));
  const prefix = `m${windowId}`;
  let n = 1;
  while (used.has(`${prefix}${n}`)) n += 1;
  return `${prefix}${n}`;
}

// --------------------------------------------------------------------- boot

async function boot() {
  bindActions();
  $('#speed').addEventListener('change', () => {
    if (running) {
      stopRun();
      runRemaining();
    }
  });
  try {
    const data = await api('/api/demos');
    demos = data.demos;
    await refresh();
    renderDemos();
    setStatus(`已连接 · seq ${state.seq}`, 'ok');
  } catch (err) {
    setStatus(`无法连接本地服务：${err.message}`, 'err');
  }
  setInterval(() => {
    if (!busy) refresh();
  }, 700);
}

boot();
