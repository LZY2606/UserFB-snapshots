// 浏览器端：只使用原生 API（fetch / EventSource / crypto.randomUUID），无框架无依赖。
const $ = (sel) => document.querySelector(sel);
const api = async (path, payload = {}, headers = {}) => {
  const res = await fetch(path, {
    method: 'POST',
    headers: { 'content-type': 'application/json', ...headers },
    body: JSON.stringify(payload),
  });
  if (!res.ok) throw new Error(`${path} HTTP ${res.status}: ${await res.text()}`);
  return res.json();
};

let state = null;
const openGroups = new Set();          // 展开的聚合 key
const pendingTokens = new Set();       // 本地挂起、等待手动完成的操作
const actionRequestIds = new Map();    // eventId -> 稳定 requestId（重试复用）
const actionStatus = new Map();        // eventId -> 展示信息

// 与 scripts/emit-events.mjs 中场景等价的事件载荷，浏览器按钮走同一个 /api/events
const baseEvent = { docId: 'doc-A', reason: 'share-request', kind: 'persistent', channels: ['persistent'], ttl: 60000, version: 1 };
const scenarios = {
  demo: [
    { ...baseEvent, id: `demo-toast-${Date.now()}`, kind: 'toast', channels: ['toast', 'persistent'], reason: 'sync-done', title: '同步完成', body: '文档已保存到本地', ttl: 45000 },
    { ...baseEvent, id: `demo-act-${Date.now()}`, kind: 'action', reason: 'share-request', title: '共享请求待处理', body: '同事请求访问 doc-A', actionId: 'grant-access', actionLabel: '允许访问', ttl: 90000, version: 3 },
    { ...baseEvent, id: `demo-p-${Date.now()}`, reason: 'conflict', title: '存在冲突副本', body: '请检查后合并', ttl: 120000 },
  ],
  burst: [1, 2, 3].map((n) => ({ ...baseEvent, id: `burst-${Date.now()}-${n}`, reason: 'mention', title: `提到你 #${n}`, source: '浏览器/burst' })),
  action: [{ ...baseEvent, id: `act-${Date.now()}`, kind: 'action', reason: 'share-request', title: '共享请求', actionId: 'grant-access', actionLabel: '允许访问', ttl: 30000, version: 2 }],
  held: [1, 2].map((n) => ({ ...baseEvent, id: `held-${Date.now()}-${n}`, reason: 'offline-queue', title: `离线期间的事件（按住）#${n}`, hold: true, source: '浏览器/held' })),
  late: [{ ...baseEvent, id: `late-${Date.now()}`, reason: 'offline-queue', title: '迟到的离线事件', createdAt: Date.now() - 75000, ttl: 60000, source: '浏览器/late' }],
};

function pop(msg, kind = 'info') {
  const el = document.createElement('div');
  el.className = `pop ${kind}`;
  el.textContent = msg;
  $('#toast-stack').appendChild(el);
  setTimeout(() => el.remove(), 4200);
}

function fmtTime(ms) {
  return new Date(ms).toLocaleTimeString('zh-CN', { hour12: false });
}

// —— SSE：服务端任何状态变化都会推送完整快照 ——
const es = new EventSource('/api/stream');
es.onopen = () => $('#conn-dot').classList.add('on');
es.onerror = () => $('#conn-dot').classList.remove('on');
es.onmessage = (ev) => {
  state = JSON.parse(ev.data);
  render();
};

function render() {
  if (!state) return;
  $('#clock-label').textContent = `虚拟时钟 ${state.nowIso}`;
  $('#held-count').textContent = state.heldCount;
  $('#undo-depth').textContent = state.undoDepth;
  $('#btn-undo').disabled = state.undoDepth === 0;

  renderToasts();
  renderGroups();
  renderHeld();
  renderPending();
  renderCounters();
}

function renderToasts() {
  const box = $('#toasts');
  box.innerHTML = '';
  if (!state.toasts.length) {
    box.innerHTML = '<p class="hint">（暂无短暂提示）</p>';
    return;
  }
  for (const t of state.toasts) {
    const card = document.createElement('div');
    card.className = 'toast-card';
    card.innerHTML = `<div><b>${t.title}</b><div class="meta">${t.id} · ${fmtTime(t.createdAt)} · 来源 ${t.source}</div></div>`;
    const btn = document.createElement('button');
    btn.className = 'btn secondary small';
    btn.textContent = '关闭提示';
    // 关键：关闭 toast 只调 dismiss 接口，服务端不会动 readAt
    btn.onclick = async () => {
      await api('/api/toast/dismiss', { eventId: t.id });
      pop(`短暂提示已关闭（持久通知的已读状态不变）`);
    };
    card.appendChild(btn);
    box.appendChild(card);
  }
}

function renderGroups() {
  const box = $('#groups');
  box.innerHTML = '';
  $('#empty-hint').hidden = state.groups.length > 0;
  for (const g of state.groups) {
    const card = document.createElement('div');
    card.className = 'group' + (openGroups.has(g.key) ? ' open' : '');

    const head = document.createElement('div');
    head.className = 'group-head';
    const badges = [
      `<span class="badge">聚合 ${g.count} 条 · 30 秒窗口</span>`,
      g.unread ? `<span class="badge unread">未读 ${g.unread}</span>` : '<span class="badge">全部已读</span>',
      g.actionable ? `<span class="badge action">可操作 ${g.actionable}</span>` : '',
      g.members.some((m) => m.expired) ? '<span class="badge expired">含已过期</span>' : '',
    ].filter(Boolean).join('');
    head.innerHTML = `<span>▸</span><span class="group-title">${g.docId} / ${g.reason}</span><span class="badges">${badges}</span>`;
    head.onclick = () => {
      openGroups.has(g.key) ? openGroups.delete(g.key) : openGroups.add(g.key);
      card.classList.toggle('open');
    };

    const actions = document.createElement('div');
    actions.className = 'group-actions';
    actions.onclick = (e) => e.stopPropagation();
    const readBtn = document.createElement('button');
    readBtn.className = 'btn small';
    readBtn.textContent = '已读';
    readBtn.onclick = () => startOp('read', g.members.map((m) => m.id), g);
    const clearBtn = document.createElement('button');
    clearBtn.className = 'btn small secondary';
    clearBtn.textContent = '清除';
    clearBtn.onclick = () => startOp('clear', g.members.map((m) => m.id), g);
    actions.append(readBtn, clearBtn);
    head.appendChild(actions);
    card.appendChild(head);

    const members = document.createElement('div');
    members.className = 'members';
    for (const m of g.members) members.appendChild(renderMember(m));
    card.appendChild(members);
    box.appendChild(card);
  }
}

function renderMember(m) {
  const el = document.createElement('div');
  el.className = 'member' + (m.read ? '' : ' unread');
  const tags = [
    m.read ? '<span class="tag read">已读</span>' : '<span class="tag">未读</span>',
    `<span class="tag">v${m.version}</span>`,
    `<span class="tag">有效期至 ${fmtTime(m.expiresAt)}</span>`,
    m.expired ? '<span class="tag expired">已过期：保留历史说明，动作不可执行</span>' : '',
    m.actionExecuted ? `<span class="tag done">动作已执行 · 回执 #${m.receiptNo}</span>` : '',
  ].filter(Boolean).join('');
  el.innerHTML = `
    <div class="id">事件身份：${m.id}</div>
    <p class="body">${m.title} —— ${m.body}</p>
    <div class="line"><span class="src">来源：${m.src ?? m.source} · 发生于 ${fmtTime(m.createdAt)}</span>${tags}</div>`;

  if (m.actionId) {
    const line = document.createElement('div');
    line.className = 'line';
    const btn = document.createElement('button');
    btn.className = 'btn small';
    btn.textContent = m.actionLabel || '执行动作';
    // 已执行才禁用；过期事件仍可点击，由服务端拒绝并计入 blockedExpired，历史说明始终保留
    btn.disabled = m.actionExecuted;
    if (m.expired) btn.classList.add('secondary');
    btn.onclick = () => runAction(m);
    line.appendChild(btn);
    const note = actionStatus.get(m.id);
    if (note) {
      const s = document.createElement('span');
      s.className = 'src';
      s.textContent = note;
      line.appendChild(s);
    }
    el.appendChild(line);
  }
  return el;
}

// —— 已读 / 清除：先 begin 冻结“点击时可见的成员”，再 complete ——
async function startOp(type, memberIds, group) {
  const label = type === 'read' ? '已读' : '清除';
  const begin = await api('/api/ops/begin', { type, memberIds });
  const scopeText = begin.memberIds.join(', ');
  if ($('#cfg-suspend').checked) {
    pendingTokens.add(begin.token);
    pop(`${label}操作已挂起，冻结成员：${scopeText}。现在可投递新事件，新事件不会被波及。`);
    return;
  }
  await finishOp(begin.token, label, scopeText, group);
}

async function finishOp(token, label, scopeText) {
  const headers = $('#cfg-drop').checked ? { 'x-simulate-drop-reply': '1' } : {};
  try {
    const result = await api('/api/ops/complete', { token }, headers);
    pop(`${label}完成，实际作用成员：${result.affected.join(', ') || '（无）'}`);
  } catch {
    // 回复在传输层丢失：服务端其实已执行。重试同一 token，服务端只回原结果、不重复执行
    pop(`${label}的确认回复丢失，正在用同一请求重试…`, 'err');
    const retry = await api('/api/ops/complete', { token });
    pop(`重试拿到原回执：${label}作用成员 ${retry.affected.join(', ')}，未重复执行`);
  } finally {
    pendingTokens.delete(token);
  }
}

async function runAction(m) {
  if (!actionRequestIds.has(m.id)) actionRequestIds.set(m.id, crypto.randomUUID());
  const requestId = actionRequestIds.get(m.id);
  // 点击动作前提交当前事件版本做校验；勾选故障注入时故意带错版本
  const expectedVersion = $('#cfg-bad-version').checked ? m.version + 1 : m.version;
  const headers = $('#cfg-drop').checked ? { 'x-simulate-drop-reply': '1' } : {};
  try {
    const r = await api('/api/action', { eventId: m.id, requestId, expectedVersion }, headers);
    if (!r.ok) {
      if (r.code === 'VERSION_MISMATCH') {
        actionStatus.set(m.id, `版本校验失败：提交 v${expectedVersion}，当前 v${r.currentVersion}，动作未执行`);
      } else if (r.code === 'EXPIRED') {
        actionStatus.set(m.id, `事件已过期（有效期至 ${fmtTime(r.expiresAt)}），动作被拒绝，历史说明保留`);
      }
      pop('动作被服务端拒绝：' + r.code, 'err');
    } else {
      actionStatus.set(m.id, r.duplicate
        ? `重试返回原回执 #${r.receiptNo}（duplicate），动作只执行一次`
        : `动作已执行，回执 #${r.receiptNo}`);
      pop(r.duplicate ? `幂等命中：原回执 #${r.receiptNo}` : `动作执行成功，回执 #${r.receiptNo}`);
    }
  } catch {
    actionStatus.set(m.id, '确认回复丢失，点击同一动作将用原 requestId 重试');
    pop('动作确认回复丢失：动作已在服务端执行，请再次点击动作按钮重试', 'err');
  }
  render();
}

function renderHeld() {
  const ul = $('#held-list');
  ul.innerHTML = '';
  for (const h of state.held) {
    const li = document.createElement('li');
    li.textContent = `${h.id} · ${h.title}（发生于 ${fmtTime(h.createdAt)}）`;
    ul.appendChild(li);
  }
}

function renderPending() {
  const box = $('#pending-box');
  const list = $('#pending-list');
  const pend = state.pendingOps.filter((p) => pendingTokens.has(p.token) && p.status === 'pending');
  box.hidden = pend.length === 0;
  list.innerHTML = '';
  for (const p of pend) {
    const li = document.createElement('li');
    li.textContent = `${p.type} · token ${p.token.slice(0, 18)}… · 冻结 ${p.memberCount} 条：${p.memberIds.join(', ')}`;
    list.appendChild(li);
  }
}

const COUNTER_LABELS = {
  received: '事件接收', held: '进入按住队列', released: '迟到事件释放',
  readMarked: '已读落章', cleared: '清除落章', undoRestored: '撤销恢复',
  undoExpiredSkipped: '撤销时跳过已过期', toastDismissed: '短暂提示关闭',
  actionsExecuted: '动作实际执行', duplicateReplies: '幂等重复回复',
  blockedVersion: '版本校验拦截', blockedExpired: '过期拦截',
};
function renderCounters() {
  const tbl = $('#counters');
  tbl.innerHTML = '';
  for (const [k, label] of Object.entries(COUNTER_LABELS)) {
    const tr = document.createElement('tr');
    tr.innerHTML = `<td>${label}</td><td>${state.counters[k]}</td>`;
    tbl.appendChild(tr);
  }
}

// —— 控制面板接线 ——
document.querySelectorAll('[data-advance]').forEach((btn) => {
  btn.onclick = () => api('/api/clock/advance', { ms: Number(btn.dataset.advance) });
});
$('#btn-advance-custom').onclick = () => {
  const ms = Number($('#advance-ms').value);
  if (ms >= 0) api('/api/clock/advance', { ms });
};
$('#btn-release-all').onclick = () => api('/api/held/release', {});
$('#btn-release-one').onclick = () => api('/api/held/release', { limit: 1 });
$('#btn-undo').onclick = async () => {
  const r = await api('/api/undo', {});
  pop(`撤销清除：恢复 ${r.restored.length} 条${r.skippedExpired.length ? `，跳过已过期 ${r.skippedExpired.length} 条` : ''}`);
};
$('#btn-apply-delay').onclick = async () => {
  await api('/api/config', { opDelayMs: Number($('#cfg-delay').value) || 0 });
  pop('服务回复延迟已更新');
};
$('#btn-complete-pending').onclick = async () => {
  for (const token of [...pendingTokens]) {
    await finishOp(token, '挂起操作', '(冻结范围)');
  }
};
document.querySelectorAll('[data-scenario]').forEach((btn) => {
  btn.onclick = () => api('/api/events', scenarios[btn.dataset.scenario]);
});
$('#btn-reset').onclick = async () => {
  await api('/api/reset', {});
  pendingTokens.clear();
  actionRequestIds.clear();
  actionStatus.clear();
  openGroups.clear();
  pop('状态已重置');
};
