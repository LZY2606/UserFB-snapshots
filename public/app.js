/**
 * Browser-side host-dialog proxy UI.
 *
 * All dialog state lives on the local Node server; this page only draws it and
 * sends numbered intents (draft, click, wait, close). No window.confirm /
 * alert / prompt is ever called: every confirmation box below is plain DOM.
 */

import {
  RESOLUTION_LABEL,
  SCENARIO_META,
  escapeHtml,
  queueGroups,
  waitEdgeView,
  cycleBanner,
  terminalView,
  scenarioResultHtml,
  resolutionLine,
} from './view.js';

const state = {
  data: null,
  draftTimers: new Map(),
  pendingDraft: new Map(),
  winNodes: new Map(),
  dialogNodes: new Map(),
  focusedDraft: null,
  scenarioResult: null,
  autoChildCounter: 0,
  waitFrom: '',
  waitTo: '',
};

const els = {
  conn: document.getElementById('conn-badge'),
  seq: document.getElementById('seq'),
  reset: document.getElementById('reset-btn'),
  windows: document.getElementById('windows'),
  queue: document.getElementById('queue'),
  graph: document.getElementById('wait-graph'),
  edgeCount: document.getElementById('edge-count'),
  cycle: document.getElementById('cycle-banner'),
  scenarios: document.getElementById('scenarios'),
  scenarioResult: document.getElementById('scenario-result'),
  lastAction: document.getElementById('last-action'),
  eventLog: document.getElementById('event-log'),
  stats: document.getElementById('stats'),
};

function toast(title, message, isError = false) {
  const node = document.createElement('div');
  node.className = isError ? 'toast err' : 'toast';
  node.innerHTML = `<div class="t-title">${escapeHtml(title)}</div><div>${escapeHtml(message)}</div>`;
  document.body.appendChild(node);
  setTimeout(() => node.remove(), 4200);
}

async function api(path, body) {
  const response = await fetch(path, {
    method: body === undefined ? 'GET' : 'POST',
    headers: body === undefined ? {} : {'content-type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  let data = null;
  try {
    data = await response.json();
  } catch {
    /* empty body */
  }
  return {status: response.status, data};
}

function connectStream() {
  const stream = new EventSource('/api/stream');
  stream.addEventListener('open', () => {
    els.conn.className = 'badge badge-ok';
    els.conn.textContent = '已连接本地服务';
  });
  stream.addEventListener('state', (event) => {
    state.data = JSON.parse(event.data);
    render();
  });
  stream.addEventListener('error', () => {
    els.conn.className = 'badge badge-err';
    els.conn.textContent = '重连中…';
  });
  return stream;
}

/* ------------------------------------------------------------------ */
/* Window layout                                                      */
/* ------------------------------------------------------------------ */

function ensureWindowNode(win) {
  let node = state.winNodes.get(win.id);
  if (!node) {
    node = document.createElement('div');
    node.className = 'win';
    node.dataset.windowId = win.id;
    node.innerHTML = `
      <div class="win-titlebar">
        <div class="win-dots"><span></span><span></span><span></span></div>
        <span class="win-title"></span>
        <span class="win-tag"></span>
        <span class="win-spacer"></span>
        <span class="win-state"></span>
        <button class="btn win-toggle" data-act="toggle-window" type="button"></button>
      </div>
      <div class="win-body">
        <div class="dialog-list"></div>
        <div class="win-empty" hidden>
          <span class="big">✦</span>
          <span>该窗口暂时没有待处理对话框。<br/>可在下方新建一个请求，或运行演示。</span>
        </div>
        <form class="dialog-form" autocomplete="off">
          <div class="dialog-form-row">
            <input class="grow" name="title" placeholder="新请求标题" value="插件确认" />
            <input class="num" name="timeout" type="number" min="0" step="500" placeholder="超时ms" />
          </div>
          <div class="dialog-form-actions">
            <button class="btn" data-act="create" type="submit">新建请求</button>
            <span class="hint">同窗无关请求按到达顺序排队</span>
          </div>
        </form>
      </div>
      <div class="win-closed-veil">
        <div>
          <p>窗口已关闭。<br/>该窗口拥有的未完成请求均以 window-closed 取消；<br/>其他窗口中等待它们的请求收到“窗口关闭取消”。</p>
          <button class="btn" data-act="open-window" type="button">重新打开此窗口</button>
        </div>
      </div>`;
    state.winNodes.set(win.id, node);
  }
  return node;
}

function updateWindowHeader(node, win) {
  node.classList.toggle('closed', win.closed);
  node.querySelector('.win-title').textContent = win.name;
  node.querySelector('.win-tag').textContent = win.id;
  const badge = node.querySelector('.win-state');
  badge.textContent = win.closed ? '已关闭' : '运行中';
  badge.classList.toggle('closed', win.closed);
  const toggle = node.querySelector('.win-toggle');
  toggle.textContent = win.closed ? '重新打开' : '关闭窗口';
  toggle.dataset.act = win.closed ? 'openW' : 'closeW';
  toggle.dataset.window = win.id;
  const form = node.querySelector('.dialog-form');
  form.hidden = win.closed;
  form.querySelector('[name=title]').disabled = win.closed;
  form.querySelector('[name=timeout]').disabled = win.closed;
  form.querySelector('[data-act=create]').disabled = win.closed;
}

function renderWindows() {
  const wins = state.data.windows;
  for (const staleId of [...state.winNodes.keys()]) {
    if (!wins.some((w) => w.id === staleId)) {
      state.winNodes.get(staleId).remove();
      state.winNodes.delete(staleId);
    }
  }
  for (const win of wins) {
    const node = ensureWindowNode(win);
    updateWindowHeader(node, win);
    if (!node.isConnected) els.windows.appendChild(node);
  }
  // keep DOM order in sync with server order
  for (const win of wins) {
    const node = state.winNodes.get(win.id);
    els.windows.appendChild(node);
  }
  renderDialogs();
}

/* ------------------------------------------------------------------ */
/* Dialog rendering (incremental, so typing is never interrupted)     */
/* ------------------------------------------------------------------ */

function requestsForWindow(windowId) {
  return state.data.requests
    .filter((r) => r.windowId === windowId)
    .sort((a, b) => a.arrival - b.arrival);
}

function ensureDialogNode(req) {
  let node = state.dialogNodes.get(req.id);
  if (!node) {
    node = document.createElement('div');
    node.className = 'dialog';
    node.dataset.reqId = req.id;
    node.innerHTML = `
      <div class="dialog-head">
        <span class="id-badge"></span>
        <span class="child-chip" hidden>子框</span>
        <span class="depth"></span>
        <span class="win-chip"></span>
      </div>
      <div class="dialog-body">
        <div class="dialog-title"></div>
        <div class="dialog-message"></div>
        <textarea spellcheck="false" aria-label="${escapeHtml(req.id)} 的输入"></textarea>
      </div>
      <div class="child-results" hidden></div>
      <div class="waiting-line" hidden></div>
      <div class="dialog-actions">
        <button class="btn btn-secondary" data-act="cancel" type="button">取消</button>
        <button class="btn btn-primary" data-act="confirm" type="button">确认</button>
        <button class="btn btn-help" data-act="help" type="button">帮助 / 子请求</button>
      </div>
      <div class="terminal-strip" hidden></div>
      <div class="dialog-foot">
        <span class="fifo-note"></span>
        <span class="spacer"></span>
        <span class="mono seq-note"></span>
      </div>
      <div class="dialog-demo" hidden>
        <button class="btn" data-act="race-timeout" type="button">竞态：超时先到</button>
        <button class="btn" data-act="race-click" type="button">竞态：点击先到</button>
        <button class="btn" data-act="timeout-now" type="button">立即超时</button>
      </div>`;
    node.querySelector('textarea').addEventListener('input', (event) => {
      onDraftInput(req.id, event.target.value);
    });
    node.querySelector('textarea').addEventListener('focus', () => {
      state.focusedDraft = req.id;
    });
    node.querySelector('textarea').addEventListener('blur', () => {
      if (state.focusedDraft === req.id) state.focusedDraft = null;
      flushDraft(req.id);
    });
    state.dialogNodes.set(req.id, node);
  }
  return node;
}

function updateDialogNode(node, req) {
  node.dataset.reqId = req.id;
  node.classList.toggle('is-child', Boolean(req.parentId));
  node.classList.toggle('is-queued', req.status === 'queued');
  node.classList.toggle('is-terminal', Boolean(req.terminal));

  const head = node.querySelector('.dialog-head');
  head.querySelector('.id-badge').textContent = req.id;
  const childChip = head.querySelector('.child-chip');
  childChip.hidden = !req.parentId;
  childChip.textContent = req.parentId ? `子框 · 父 ${req.parentId}` : '';
  head.querySelector('.depth').textContent = req.depth > 0 ? `嵌套层级 ${req.depth}` : '';
  head.querySelector('.win-chip').textContent = req.windowName;

  node.querySelector('.dialog-title').textContent = req.title;
  node.querySelector('.dialog-message').textContent = req.message;

  const textarea = node.querySelector('textarea');
  if (state.focusedDraft !== req.id) {
    const pending = state.pendingDraft.get(req.id);
    const value = pending ?? req.draft;
    if (textarea.value !== value) textarea.value = value;
  }
  textarea.disabled = Boolean(req.terminal);

  const actions = node.querySelector('.dialog-actions');
  actions.hidden = Boolean(req.terminal);
  for (const btn of actions.querySelectorAll('button')) {
    btn.disabled = Boolean(req.terminal) || req.status === 'queued';
  }

  const waitLine = node.querySelector('.waiting-line');
  if (req.waitOn) {
    waitLine.hidden = false;
    waitLine.textContent = `⏳ 正在等待请求 ${req.waitOn}（窗口 ${
      state.data.requests.find((r) => r.id === req.waitOn)?.windowId ?? '?'
    }）的结果`;
  } else {
    waitLine.hidden = true;
  }

  const childBox = node.querySelector('.child-results');
  const pendingChildren = state.data.requests.filter((r) => r.parentId === req.id && !r.terminal);
  if (req.childResults.length || pendingChildren.length) {
    childBox.hidden = false;
    childBox.innerHTML =
      `<span>子框：</span>` +
      req.childResults
        .map(
          (c) =>
            `<span class="chip ${c.kind === 'confirm' ? 'confirm' : 'cancel'}">${escapeHtml(c.childId)} ${
              c.kind === 'confirm' ? '确认' : RESOLUTION_LABEL[c.outcome] ?? c.kind
            } · seq ${c.seq}</span>`,
        )
        .join('') +
      pendingChildren
        .map((c) => `<span class="chip">${escapeHtml(c.id)} 打开中</span>`)
        .join('') +
      (req.waitResolutions.length
        ? req.waitResolutions
            .map(
              (w) =>
                `<span class="chip ${w.confirmed ? 'confirm' : 'cancel'}">等待 ${escapeHtml(
                  resolutionLine(w),
                )}</span>`,
            )
            .join('')
        : '');
  } else {
    childBox.hidden = true;
  }

  const strip = node.querySelector('.terminal-strip');
  const term = terminalView(req);
  if (term) {
    strip.hidden = false;
    strip.className = `terminal-strip ${term.kind}`;
    const confirmed = term.confirmed ? ' · confirmed=true' : ' · confirmed=false';
    const parentNote = term.deliveredToParent
      ? `<span>结果已交回父框 ${escapeHtml(term.deliveredToParent)}</span>`
      : '';
    strip.innerHTML = `<b>${escapeHtml(term.label)}</b>${escapeHtml(confirmed)} ${parentNote}
      <span class="seq-pill">seq ${term.seq} · ${escapeHtml(term.by)}</span>`;
  } else {
    strip.hidden = true;
    strip.innerHTML = '';
  }

  const fifoNote = node.querySelector('.fifo-note');
  if (req.terminal) {
    fifoNote.textContent = '终态已提交，后续事件记为迟到';
  } else if (req.parentId) {
    fifoNote.textContent = '显式子框：可越过父请求的串行等待';
  } else if (req.status === 'open') {
    fifoNote.textContent = '当前窗口可交互请求';
  } else if (req.status === 'queued') {
    fifoNote.textContent = '等待同窗口前序请求完成（非显式子框）';
  } else {
    fifoNote.textContent = '';
  }
  node.querySelector('.seq-note').textContent =
    req.status === 'queued' ? `到达 #${req.arrival}` : `seq ${req.activatedSeq ?? req.createdAtSeq}`;

  node.querySelector('.dialog-demo').hidden = Boolean(req.terminal);
}

function renderDialogs() {
  const seen = new Set();
  for (const win of state.data.windows) {
    const winNode = state.winNodes.get(win.id);
    if (!winNode) continue;
    const list = winNode.querySelector('.dialog-list');
    const requests = requestsForWindow(win.id);
    for (const req of requests) {
      seen.add(req.id);
      const node = ensureDialogNode(req);
      updateDialogNode(node, req);
      list.appendChild(node);
    }
    const empty = winNode.querySelector('.win-empty');
    empty.hidden = requests.length > 0;
    empty.style.display = requests.length > 0 ? 'none' : 'block';
  }
  for (const [id, node] of [...state.dialogNodes]) {
    if (!seen.has(id)) {
      node.remove();
      state.dialogNodes.delete(id);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Draft syncing                                                      */
/* ------------------------------------------------------------------ */

function onDraftInput(id, value) {
  state.pendingDraft.set(id, value);
  clearTimeout(state.draftTimers.get(id));
  const timer = setTimeout(() => {
    state.draftTimers.delete(id);
    sendDraft(id);
  }, 220);
  state.draftTimers.set(id, timer);
}

function flushDraft(id) {
  const timer = state.draftTimers.get(id);
  if (timer) {
    clearTimeout(timer);
    state.draftTimers.delete(id);
    sendDraft(id);
  }
}

async function sendDraft(id) {
  if (!state.pendingDraft.has(id)) return;
  const draft = state.pendingDraft.get(id);
  state.pendingDraft.delete(id);
  const {data} = await api(`/api/requests/${encodeURIComponent(id)}/draft`, {draft});
  if (!data?.ok) {
    if (data?.result?.reason === 'request-already-settled') {
      toast('草稿未写入', `请求 ${id} 已由序号 ${data.result.winnerSeq} 完成`, true);
    }
  }
}

/* ------------------------------------------------------------------ */
/* Actions                                                            */
/* ------------------------------------------------------------------ */

async function actClick(id, action) {
  const {data} = await api(`/api/requests/${encodeURIComponent(id)}/click`, {action});
  if (data?.ok && data?.applied) return;
  const result = data?.result ?? {};
  if (result.reason === 'child-still-open') {
    toast(
      '父框暂不能继续',
      `子框 ${result.childId} 仍打开；先关闭子框，把结果交回父框后再继续父框。`,
      true,
    );
    return;
  }
  toast(
    '迟到点击被忽略',
    `请求 ${id} 已由序号 ${result.winnerSeq ?? '?'} 完成（${result.terminal?.kind ?? '?'}），不再二次提交。`,
    true,
  );
}

async function actHelp(id) {
  const req = state.data.requests.find((r) => r.id === id);
  if (!req) return;
  state.autoChildCounter += 1;
  const suffix = state.autoChildCounter;
  const {data} = await api('/api/requests', {
    id: `${id}-help-${suffix}`,
    windowId: req.windowId,
    parentId: id,
    title: `${req.title} · 帮助子框`,
    message: `由“帮助”按钮打开的子对话框，明确声明父请求 ${id}。`,
    draft: '',
  });
  if (!data?.ok) toast('无法打开子框', data?.result?.reason ?? '未知原因', true);
}

async function actCreate(windowId, form) {
  const title = form.querySelector('[name=title]').value.trim() || '插件确认';
  const timeoutRaw = form.querySelector('[name=timeout]').value.trim();
  const timeoutMs = timeoutRaw ? Math.max(0, Number(timeoutRaw)) : 0;
  const {data} = await api('/api/requests', {
    windowId,
    title,
    message: '插件请求宿主显示确认框；宿主在浏览器内渲染。',
    timeoutMs: Number.isFinite(timeoutMs) && timeoutMs > 0 ? timeoutMs : 0,
  });
  if (!data?.ok) toast('无法创建请求', data?.result?.reason ?? '未知原因', true);
}

async function actToggleWindow(windowId, verb) {
  const {data} = await api(`/api/windows/${encodeURIComponent(windowId)}/${verb}`, {});
  if (!data?.ok) {
    toast(`${verb === 'close' ? '关闭' : '打开'}窗口失败`, data?.result?.reason ?? '未知原因', true);
    return;
  }
  if (verb === 'close') {
    const cancelled = data.result.cancelledRequestIds;
    toast('窗口已关闭', `仅取消该窗口拥有的请求：${cancelled.join('、') || '无'}。等待者收到窗口关闭取消。`);
  }
}

async function actRace(id, order) {
  const {data} = await api(`/api/requests/${encodeURIComponent(id)}/race`, {
    order: order === 'timeout-first' ? 'timeout-first' : 'click-first',
    click: 'confirm',
  });
  if (data?.ok) {
    toast('竞态已裁决', data.state?.lastAction?.message ?? '');
  }
}

async function actSubmitWait(from, to) {
  const {data, status} = await api('/api/waits', {from, to});
  if (!data?.ok) {
    if (data?.result?.reason === 'cycle') {
      toast('拒绝等待：形成环路', data.result.cycle.display, true);
    } else {
      toast('等待被拒绝', data.result?.reason ?? '未知原因', true);
    }
  }
}

async function runScenario(name) {
  const {data} = await api(`/api/scenarios/${encodeURIComponent(name)}`, {});
  if (!data?.ok) {
    toast('演示失败', data?.reason ?? '未知原因', true);
    return;
  }
  state.scenarioResult = data;
  clearUi();
  renderScenarioResult();
  // The scenario response includes a fresh state; SSE will also deliver it.
  if (data.state) {
    state.data = data.state;
    render();
  }
}

/**
 * Drop every rendered window/dialog and pending draft when the whole server
 * state is replaced (scenario or reset). Removing the nodes matters: otherwise
 * the recycled maps would leave orphan dialogs in the page.
 */
function clearUi() {
  for (const node of state.dialogNodes.values()) node.remove();
  state.dialogNodes.clear();
  for (const node of state.winNodes.values()) node.remove();
  state.winNodes.clear();
  state.pendingDraft.clear();
  for (const timer of state.draftTimers.values()) clearTimeout(timer);
  state.draftTimers.clear();
  state.focusedDraft = null;
  state.waitFrom = '';
  state.waitTo = '';
}

function renderScenarioResult() {
  const r = state.scenarioResult;
  if (!r) {
    els.scenarioResult.hidden = true;
    return;
  }
  els.scenarioResult.hidden = false;
  els.scenarioResult.innerHTML = scenarioResultHtml(r);
}

/* ------------------------------------------------------------------ */
/* Queue, wait graph, log                                             */
/* ------------------------------------------------------------------ */

function renderQueue() {
  if (!state.data.requests.length) {
    els.queue.innerHTML = '<div class="queue-empty">还没有请求。在两个窗口中新建请求，或运行左侧演示。</div>';
    return;
  }
  const groups = queueGroups(state.data);
  const sections = groups.map(({win, rows}) => {
    const color = win.id === 'win-a' ? '#2b6ef2' : '#8a4de0';
    const items = rows
      .map(({req: r, status: st}) =>
        `<div class="queue-item" data-req="${escapeHtml(r.id)}">
          <span class="id">${escapeHtml(r.id)}</span>
          ${r.parentId ? `<span class="depth-tag">子·${escapeHtml(r.parentId)}</span>` : ''}
          <span class="title">${escapeHtml(r.title)}</span>
          ${r.waitOn ? `<span class="wait-tag">→${escapeHtml(r.waitOn)}</span>` : ''}
          <span class="status-pill ${st.cls}">${st.label}</span>
        </div>`,
      )
      .join('');
    return `<div class="queue-group ${win.closed ? 'closed' : ''}">
      <div class="queue-group-head">
        <span class="wdot" style="background:${color}"></span>
        <span>${escapeHtml(win.name)}</span>
        <span class="win-tag">${escapeHtml(win.id)}</span>
        ${win.closed ? '<span class="closed-tag">已关闭 · 队列已取消</span>' : ''}
      </div>${items}</div>`;
  });
  els.queue.innerHTML = sections.join('') || '<div class="queue-empty">所有请求均已完成。</div>';
}

function renderGraph() {
  const edges = waitEdgeView(state.data);
  const cycle = state.data.cycle;
  els.edgeCount.textContent = `${edges.length} 条等待边`;
  const all = state.data.requests.filter((r) => !r.terminal);

  // Rebuild only the edge list (and the empty hint); the wait form below stays
  // mounted so select choices are never lost while the state updates.
  let list = els.graph.querySelector('.edge-list, .no-edges');
  if (list) {
    if (edges.length) {
      list.className = 'edge-list';
      list.innerHTML = edges
        .map(
          (e) =>
            `<div class="edge-row ${e.crossWindow ? 'cross' : ''} ${e.inCycle ? 'cycle' : ''}">` +
            `<span class="node">${escapeHtml(e.from)}</span><span class="arrow">→</span>` +
            `<span class="node">${escapeHtml(e.to)}</span>` +
            `<span class="via">${escapeHtml(e.fromWindowId)} → ${escapeHtml(e.toWindowId ?? '?')}${
              e.crossWindow ? ' · 跨窗' : ''
            }</span></div>`,
        )
        .join('');
    } else {
      list.className = 'no-edges';
      list.textContent = '暂无等待边。用下方表单登记跨窗等待（例如 a→b、b→c，再试 c→a）。';
    }
  } else {
    els.graph.insertAdjacentHTML(
      'afterbegin',
      edges.length
        ? '<div class="edge-list"></div>'
        : '<div class="no-edges">暂无等待边。用下方表单登记跨窗等待（例如 a→b、b→c，再试 c→a）。</div>',
    );
    if (edges.length) {
      const created = els.graph.querySelector('.edge-list');
      created.innerHTML = edges
        .map(
          (e) =>
            `<div class="edge-row ${e.crossWindow ? 'cross' : ''} ${e.inCycle ? 'cycle' : ''}">` +
            `<span class="node">${escapeHtml(e.from)}</span><span class="arrow">→</span>` +
            `<span class="node">${escapeHtml(e.to)}</span>` +
            `<span class="via">${escapeHtml(e.fromWindowId)} → ${escapeHtml(e.toWindowId ?? '?')}${
              e.crossWindow ? ' · 跨窗' : ''
            }</span></div>`,
        )
        .join('');
    }
  }

  const banner = cycleBanner(cycle, state.data.requests);
  if (banner) {
    els.cycle.hidden = false;
    els.cycle.innerHTML = `<h3>${escapeHtml(banner.header)}</h3>
      <div class="path">${escapeHtml(banner.display)}</div>
      <div style="margin-top:4px;color:#8f2830">${escapeHtml(banner.footer)}</div>`;
  } else {
    els.cycle.hidden = true;
    els.cycle.innerHTML = '';
  }

  // The wait form lives here only; create it once and refresh its options when
  // the set of open requests changes.
  const signature = all.map((r) => r.id).join(',');
  let form = els.graph.querySelector('.wait-form');
  if (!form) {
    els.graph.insertAdjacentHTML('beforeend', waitFormHtml(all, signature, state.waitFrom, state.waitTo));
    return;
  }
  if (form.dataset.signature !== signature) {
    const from = form.querySelector('[name=from]').value || state.waitFrom;
    const to = form.querySelector('[name=to]').value || state.waitTo;
    form.outerHTML = waitFormHtml(all, signature, from, to);
  }
}

function waitFormHtml(all, signature, from, to) {
  const options = (selected) =>
    all
      .map(
        (r) =>
          `<option value="${escapeHtml(r.id)}" ${r.id === selected ? 'selected' : ''}>${escapeHtml(
            r.id,
          )} · ${escapeHtml(r.windowId)}</option>`,
      )
      .join('');
  return `<div class="wait-form" data-signature="${escapeHtml(signature)}" style="margin-top:10px;border-top:1px dashed var(--line);padding-top:9px">
    <div style="font-size:11.5px;color:var(--muted);margin-bottom:5px">登记等待边（等待者 → 目标）</div>
    <div class="dialog-form-row" style="display:flex;gap:6px;align-items:center">
      <select name="from" style="flex:1;font:11.5px var(--mono);padding:5px;border:1px solid var(--line-strong);border-radius:7px">${options(
        from,
      )}</select>
      <span style="color:var(--accent);font-weight:700">→</span>
      <select name="to" style="flex:1;font:11.5px var(--mono);padding:5px;border:1px solid var(--line-strong);border-radius:7px">${options(
        to,
      )}</select>
      <button class="btn" data-act="add-wait" type="button">登记</button>
    </div>
  </div>`;
}

function renderLastAction() {
  const a = state.data.lastAction;
  if (!a) {
    els.lastAction.className = 'last-action';
    els.lastAction.textContent = '—';
    return;
  }
  const cls =
    a.type === 'cycle-rejected' || a.type === 'wait-rejected'
      ? 'last-action cycle'
      : a.late || a.type === 'create-rejected' || a.type === 'draft-rejected'
        ? 'last-action rejected'
        : 'last-action';
  els.lastAction.className = cls;
  els.lastAction.innerHTML = `<div class="la-meta"><span class="la-type">${escapeHtml(a.type)}</span>
    <span class="la-seq">seq ${a.seq ?? '?'}</span></div><div>${escapeHtml(a.message ?? '')}</div>`;
}

function renderEvents() {
  const events = state.data.events.slice().reverse();
  els.stats.textContent = `完成 ${state.data.stats.terminals} · 迟到 ${state.data.stats.lateEvents} · 拒绝等待 ${state.data.stats.rejectedWaits}`;
  els.eventLog.innerHTML = events
    .map((e) => {
      const rowClass = !e.applied ? (e.late ? 'late' : 'reject') : '';
      let detail = e.reason;
      if (e.cancelledRequestIds) detail = `取消 ${e.cancelledRequestIds.join('、') || '无'}`;
      if (!detail && e.requestId) {
        detail = `${e.requestId}${e.kind ? ' · ' + e.kind : ''}${e.targetId ? ' → ' + e.targetId : ''}`;
      }
      if (!detail && e.cycle) detail = e.cycle.display;
      detail ??= '';
      return `<li class="event-row ${rowClass}"><span class="seq">${e.seq}</span>
        <span class="etype">${escapeHtml(e.type)}</span>
        <span class="edesc">${escapeHtml(
          typeof detail === 'string' ? detail : JSON.stringify(detail),
        )}${e.late ? ' · late' : ''}${e.cycle ? ' · ' + escapeHtml(e.cycle.display) : ''}</span></li>`;
    })
    .join('');
}

function renderScenarios() {
  if (els.scenarios.childElementCount) return;
  for (const name of state.data.scenarioOrder) {
    const [title, note] = SCENARIO_META[name] ?? [name, ''];
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'scenario-btn';
    btn.dataset.scenario = name;
    btn.innerHTML = `<span class="s-name">${escapeHtml(name)}</span><span>${escapeHtml(
      title,
    )}</span><span class="s-note">${escapeHtml(note)}</span>`;
    btn.addEventListener('click', () => runScenario(name));
    els.scenarios.appendChild(btn);
  }
}

/* ------------------------------------------------------------------ */
/* Root render + events                                               */
/* ------------------------------------------------------------------ */

function render() {
  if (!state.data) return;
  const seqEl = els.seq;
  seqEl.textContent = state.data.seq;
  seqEl.classList.add('flash');
  setTimeout(() => seqEl.classList.remove('flash'), 320);
  renderScenarios();
  renderWindows();
  renderQueue();
  renderGraph();
  renderLastAction();
  renderEvents();
}

document.addEventListener('click', (event) => {
  const button = event.target.closest('button');
  if (!button) return;
  const act = button.dataset.act;
  if (!act) return;
  const dialog = button.closest('.dialog');
  const requestId = dialog?.dataset.reqId;

  if (act === 'confirm' || act === 'cancel') {
    if (requestId) actClick(requestId, act);
  } else if (act === 'help') {
    if (requestId) actHelp(requestId);
  } else if (act === 'closeW') {
    actToggleWindow(button.dataset.window, 'close');
  } else if (act === 'openW' || act === 'open-window') {
    const windowId = button.dataset.window ?? button.closest('.win')?.dataset.windowId;
    actToggleWindow(windowId, 'open');
  } else if (act === 'race-timeout') {
    if (requestId) actRace(requestId, 'timeout-first');
  } else if (act === 'race-click') {
    if (requestId) actRace(requestId, 'click-first');
  } else if (act === 'timeout-now') {
    if (requestId) {
      api(`/api/requests/${encodeURIComponent(requestId)}/timeout`, {}).then(({data}) => {
        if (!data?.applied) toast('迟到超时', data?.result?.message ?? '请求已完成', true);
      });
    }
  } else if (act === 'add-wait') {
    const form = button.closest('.wait-form');
    if (form) actSubmitWait(form.querySelector('[name=from]').value, form.querySelector('[name=to]').value);
  }
});

document.addEventListener('change', (event) => {
  if (event.target.matches('[name=from],[name=to]')) {
    if (event.target.name === 'from') state.waitFrom = event.target.value;
    else state.waitTo = event.target.value;
  }
});

document.addEventListener('submit', (event) => {
  const form = event.target.closest('.dialog-form');
  if (form) {
    event.preventDefault();
    const winNode = form.closest('.win');
    if (winNode) actCreate(winNode.dataset.windowId, form);
  }
});

els.reset.addEventListener('click', async () => {
  const {data} = await api('/api/reset', {});
  if (data?.ok) {
    clearUi();
    state.scenarioResult = null;
    renderScenarioResult();
    state.data = data.state;
    render();
    toast('状态已重置', `事件序号从 ${data.seq} 继续单调递增`);
  }
});

connectStream();
