// app.mjs — browser simulator wiring.
//
// The page hosts two actors that only talk through the Go relay:
//   Document face  -> owns the Workspace (document state + action registry)
//   Menu face      -> owns the MenuMirror (versioned tree + frozen sessions)
// Every menu packet and every click is POSTed to the Go bridge and arrives
// back via the SSE stream, so the chaos gate genuinely sits between them.

import { createDemoWorkspace, reorderFirstTwo, deleteSaveAs, atomicZoomReorg, setActionEnabled, syncCheckedFromState } from './core/seed.mjs';
import { MenuMirror } from './core/menu-mirror.mjs';
import { menuRows } from './core/menu-tree.mjs';
import { makeClick } from './core/protocol.mjs';

const BASE = window.location.origin;

const workspace = createDemoWorkspace();
const buggyToggle = document.getElementById('buggyBinding');
const toastEl = document.getElementById('toast');
let toastTimer = null;

const menuLogEntries = [];
const tapeEntries = [];

const mirror = new MenuMirror({ onEvent: handleMirrorEvent });

// ---------------------------------------------------------------- utilities

function h(tag, attrs = {}, ...children) {
  const node = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (k === 'class') node.className = v;
    else if (k === 'text') node.textContent = v;
    else if (k.startsWith('data-') || k.startsWith('aria-') || k === 'role') node.setAttribute(k, v);
    else if (k.startsWith('on') && typeof v === 'function') node.addEventListener(k.slice(2).toLowerCase(), v);
    else node[k] = v;
  }
  for (const child of children.flat()) {
    if (child == null || child === false) continue;
    node.append(child instanceof Node ? child : document.createTextNode(String(child)));
  }
  return node;
}

function clock(t) {
  const d = new Date(t || Date.now());
  const p = (n) => String(n).padStart(2, '0');
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

function toast(message, kind = '') {
  toastEl.textContent = message;
  toastEl.className = 'toast' + (kind ? ` ${kind}` : '');
  toastEl.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { toastEl.hidden = true; }, 3600);
}

async function api(path, options = {}) {
  const res = await fetch(BASE + path, {
    headers: { 'content-type': 'application/json' },
    ...options,
  });
  const body = await res.json().catch(() => ({}));
  if (!res.ok || body.ok === false) throw new Error(body.error || `HTTP ${res.status}`);
  return body;
}

function postEnvelope(lane, envelope) {
  return api(`/api/ingest/${lane}`, { method: 'POST', body: JSON.stringify(envelope) });
}

function addLogEntry(listEl, entry) {
  const li = h('li', { class: entry.level || 'info' },
    h('span', { class: 't', text: clock(entry.at) }),
    entry.code ? h('span', { class: 'code', text: `[${entry.code}] ` }) : null,
    document.createTextNode(entry.message || ''));
  listEl.prepend(li);
  while (listEl.children.length > 60) listEl.lastChild.remove();
}

function appendMenuLog(entry) {
  const e = { at: Date.now(), ...entry };
  menuLogEntries.push(e);
  if (menuLogEntries.length > 120) menuLogEntries.shift();
  addLogEntry(document.getElementById('menuLog'), e);
}

function setConn(ok, text) {
  const box = document.getElementById('connStatus');
  box.className = 'conn ' + (ok ? 'ok' : 'bad');
  document.getElementById('connText').textContent = text || (ok ? '已连接 Go 桥接 (SSE)' : '桥接连接断开');
}

function envSummary(e) {
  const parts = [e.kind];
  if (e.docId) parts.push(e.docId);
  if (e.kind === 'snapshot') parts.push(`v${e.version}`);
  if (e.kind === 'delta') parts.push(`base ${e.base} → next ${e.next}`);
  if (e.kind === 'availability') parts.push((e.changes || []).map((c) => `${c.id}=${c.enabled}`).join(', '));
  if (e.kind === 'click') parts.push(`${e.docId}/${e.actionId}@frozen-v${e.frozenVersion}`);
  if (e.kind === 'snapshot-request') parts.push(`have-v${e.haveVersion} ${e.reason}`);
  return parts.join(' · ');
}

// ---------------------------------------------------------------- SSE router

function connectSSE() {
  const es = new EventSource(`${BASE}/api/events`);
  es.addEventListener('open', () => setConn(true));
  es.onmessage = (ev) => {
    let wrapper;
    try { wrapper = JSON.parse(ev.data); } catch { return; }
    onForward(wrapper);
  };
  es.onerror = () => setConn(false, 'SSE 断开（Go 服务是否在运行？）');
  return new Promise((resolve) => es.addEventListener('open', () => resolve(es), { once: true }));
}

function onForward(w) {
  appendTape(w);
  const env = w.envelope || {};
  if (w.lane === 'down') {
    mirror.receive(env);
    return;
  }
  if (w.lane === 'up') {
    if (env.kind === 'click') handleIncomingClick(env).catch((err) => toast(`处理点击出错: ${err.message}`, 'bad'));
    else if (env.kind === 'snapshot-request') answerSnapshotRequest(env).catch((err) => toast(`快照应答失败: ${err.message}`, 'bad'));
  }
}

async function answerSnapshotRequest(req) {
  const docId = workspace.docs.has(req.docId) ? req.docId : workspace.activeId;
  const snap = workspace.snapshotFor(docId);
  appendMenuLog({ code: 'SNAPSHOT_REPLY', level: 'info', message: `收到快照请求（${req.reason}，have v${req.haveVersion}），文档侧发布 ${docId} 完整快照 v${snap.version}` });
  await postEnvelope('down', snap);
}

async function handleIncomingClick(click) {
  const verdict = workspace.dispatch(click);
  renderDocFace();
  appendMenuLog({
    code: verdict.ok ? 'CLICK_ACCEPTED' : 'CLICK_REJECTED',
    level: verdict.ok ? 'ok' : 'bad',
    message: verdict.message + (verdict.ok ? `（动作 ${verdict.actionId} 已在文档 ${verdict.docId} 执行）` : ''),
  });
  if (verdict.ok) {
    const doc = workspace.getDoc(click.docId) || workspace.active;
    const sync = syncCheckedFromState(doc, { bindingEpoch: workspace.bindingEpoch });
    if (sync) {
      await postEnvelope('down', sync);
      appendMenuLog({ code: 'CHECK_SYNC', level: 'info', message: `勾选状态变化已打包为原子 delta v${sync.base}→v${sync.next} 发布` });
    }
    renderDocFace();
  }
}

// ---------------------------------------------------------------- mirror events

function handleMirrorEvent(name, payload) {
  if (name === 'decision') {
    const level = payload.code && payload.code.startsWith('DELTA') ? 'ok'
      : payload.code === 'SNAPSHOT_APPLIED' ? 'ok'
      : payload.code === 'AVAILABILITY_UPDATED' ? 'info'
      : payload.code && (payload.code.includes('MISMATCH') || payload.code.includes('VIOLATION') || payload.code.includes('ERROR')) ? 'bad'
      : 'warn';
    appendMenuLog({ code: payload.code, level, message: payload.message, at: payload.at });
  } else if (name === 'snapshot-request') {
    postEnvelope('up', payload).catch((err) => toast(`快照请求发送失败: ${err.message}`, 'bad'));
  }
  refreshMenuFace();
}

// ---------------------------------------------------------------- document face

function renderDocTabs() {
  const box = document.getElementById('docTabs');
  box.replaceChildren();
  for (const doc of workspace.docs.values()) {
    const active = doc.id === workspace.activeId;
    const tab = h('button', {
      class: 'doc-tab' + (active ? ' active' : ''),
      role: 'tab',
      'aria-selected': active ? 'true' : 'false',
      onClick: () => switchDocument(doc.id),
    }, doc.title, h('span', { class: 'ep', text: doc.id }));
    box.append(tab);
  }
}

function renderDocState() {
  const doc = workspace.active;
  document.getElementById('docTitle').textContent = `${doc.title}（${doc.id}）`;
  document.getElementById('docEpoch').textContent = `bindingEpoch=${workspace.bindingEpoch} · 菜单 v${doc.menu.version}`;
  document.getElementById('docText').value = doc.state.text || '';
  const s = doc.state;
  const chips = [
    ['dirty', s.dirty, s.dirty ? '有未保存修改 · 保存可用' : '已保存干净 · 保存禁用', 'warn'],
    ['wrap', s.wrap, `自动换行 ${s.wrap ? '开' : '关'}`, s.wrap ? 'on' : ''],
    ['zoom', false, `缩放 ${s.zoom}%`, ''],
    ['theme', false, `主题 ${s.theme}`, ''],
    ['undo', s.undoCount > 0, `可撤销 ${s.undoCount}`, s.undoCount > 0 ? 'on' : ''],
    ['sel', s.hasSelection, s.hasSelection ? '有选区 · 剪切/复制可用' : '无选区', s.hasSelection ? 'on' : ''],
    ['clip', !!s.clipboard, s.clipboard ? '剪贴板有内容 · 粘贴可用' : '剪贴板空', !!s.clipboard ? 'on' : ''],
    ['save', false, `已保存 ${doc.saveCount} 次`, ''],
  ];
  const box = document.getElementById('docState');
  box.replaceChildren(...chips.map(([key, on, text, cls]) => h('span', { class: 'chip ' + (cls || (on ? 'on' : '')), text })));
}

function renderDocLog() {
  const ul = document.getElementById('docLog');
  ul.replaceChildren();
  // Oldest -> newest while addLogEntry prepends, so the newest verdict is on top.
  for (const v of workspace.verdicts.slice(-40)) {
    addLogEntry(ul, {
      at: v.at || Date.now(),
      level: v.ok ? 'ok' : 'bad',
      code: v.code,
      message: v.message,
    });
  }
}

function renderDocFace() {
  renderDocTabs();
  renderDocState();
  renderDocLog();
}

async function switchDocument(id) {
  const r = workspace.switchDoc(id);
  renderDocFace();
  if (!r.changed) return;
  toast(`切换活动文档 → ${id}（bindingEpoch=${r.bindingEpoch}），发布该文档完整快照`);
  try {
    await postEnvelope('down', workspace.snapshotFor(id));
  } catch (err) {
    toast(`切换后快照发送失败: ${err.message}`, 'bad');
  }
}

document.querySelectorAll('[data-doc-action]').forEach((btn) => {
  btn.addEventListener('click', async () => {
    const doc = workspace.active;
    const ep = { bindingEpoch: workspace.bindingEpoch };
    try {
      switch (btn.dataset.docAction) {
        case 'snapshot':
          await postEnvelope('down', workspace.snapshotFor(doc.id));
          toast(`已发布 ${doc.id} 完整快照 v${doc.menu.version}`);
          break;
        case 'reorder':
          await postEnvelope('down', reorderFirstTwo(doc.menu, ep));
          toast('已发布重排 delta：交换 menu.file 下前两个动作（包带 base 版本）', 'ok');
          break;
        case 'delete':
          // The document is the authority: deleting the contribution also
          // unregisters the action, so a click from the still-frozen open
          // menu is rejected with ACTION_NOT_FOUND on arrival.
          doc.removeAction('file.saveas');
          await postEnvelope('down', deleteSaveAs(doc.menu, ep));
          toast('已删除动作 file.saveas（文档侧注销 + 结构 delta）；若菜单正开着，冻结视图仍显示它', 'ok');
          break;
        case 'radio-batch':
          await postEnvelope('down', atomicZoomReorg(doc.menu, ep));
          toast('已发布原子批量改组：zoom 组整批提交，任意已发布版本恰有一个勾选', 'ok');
          break;
        case 'disable-save':
          doc.state.dirty = false;
          renderDocState();
          await postEnvelope('down', setActionEnabled(doc.menu, 'file.save', false, ep));
          toast('文档状态变为干净，availability 补丁把「保存」实时置灰', 'ok');
          break;
        case 'enable-save':
        case 'mark-dirty':
          doc.state.dirty = true;
          renderDocState();
          await postEnvelope('down', setActionEnabled(doc.menu, 'file.save', true, ep));
          toast('文档标记为已修改，「保存」恢复可用', 'ok');
          break;
      }
    } catch (err) {
      toast(`发布失败: ${err.message}`, 'bad');
    }
  });
});

// ---------------------------------------------------------------- menu face

function renderMenuContext() {
  const box = document.getElementById('menuContext');
  box.replaceChildren();
  box.append(
    h('span', { class: 'ctx', text: `绑定文档 ${mirror.docId ?? '—'}` }),
    h('span', { class: 'ctx', text: `bindingEpoch=${mirror.bindingEpoch}` }),
    h('span', { class: 'ctx', text: `提交结构版本 v${mirror.version}` }),
  );
  const s = mirror.openSession;
  if (s) {
    box.append(h('span', {
      class: 'ctx frozen',
      text: `🔒 菜单会话 ${s.sessionId.slice(-6)} 冻结于 v${s.frozenVersion}（${s.docId}）`,
    }));
    box.append(h('span', { class: 'ctx live', text: '可用状态实时刷新' }));
  } else {
    box.append(h('span', { class: 'ctx', text: '菜单关闭中 · 点击顶部菜单名打开' }));
  }
}

function renderMenuBar() {
  const bar = document.getElementById('menuBar');
  bar.replaceChildren();
  const openId = mirror.openSession?.menuId ?? null;
  for (const m of mirror.barMenus()) {
    const btn = h('button', {
      type: 'button',
      class: 'menu-top' + (openId === m.id ? ' open' : ''),
      role: 'menuitem',
      onClick: () => toggleMenu(m.id),
    }, m.label);
    bar.append(btn);
  }
  if (bar.children.length === 0) {
    bar.append(h('span', { class: 'q-empty', text: '（尚未收到菜单快照）' }));
  }
}

function toggleMenu(menuId) {
  if (mirror.openSession && mirror.openSession.menuId === menuId) {
    mirror.closeMenu('USER_TOGGLE');
  } else {
    mirror.openMenu(menuId);
  }
  refreshMenuFace();
}

function renderDropdown() {
  const stage = document.getElementById('dropdownStage');
  stage.replaceChildren();
  const s = mirror.openSession;
  if (!s) {
    stage.append(h('div', {
      class: 'dropdown-empty',
      text: '点击上方菜单栏（文件 / 编辑 / 视图 / 格式）打开原生菜单镜像。\n打开期间结构冻结，直到关闭；可用状态（置灰）仍随文档实时变化。',
    }));
    return;
  }
  const rows = mirror.openRows(s.menuId);
  const dd = h('div', { class: 'menu-dropdown', role: 'menu' });
  for (const row of rows) {
    if (row.kind === 'separator') {
      dd.append(h('div', { class: 'menu-row sep', role: 'separator', title: row.id }));
      continue;
    }
    const check = row.kind === 'radio'
      ? h('span', { class: 'check radio', text: row.checked ? '●' : '○' })
      : row.kind === 'check'
        ? h('span', { class: 'check', text: row.checked ? '✓' : '' })
        : h('span', { class: 'check', text: '' });
    const btn = h('button', {
      type: 'button',
      class: 'menu-row' + (row.enabled ? '' : ' disabled'),
      role: 'menuitem',
      'data-action-id': row.id,
      'data-index': String(row.index),
      disabled: row.enabled ? null : true,
      title: `稳定动作 ID: ${row.id}${row.enabled ? '' : '（当前不可用）'}`,
    }, check, h('span', { class: 'label', text: row.label }),
      row.shortcut ? h('span', { class: 'shortcut', text: row.shortcut }) : null,
      h('span', { class: 'aid', text: `#${row.id}` }));
    dd.append(btn);
  }
  stage.append(dd);
}

function renderBindingProbe() {
  const box = document.getElementById('bindingProbe');
  box.replaceChildren();
  const s = mirror.openSession;
  if (!s) {
    box.append(h('p', { class: 'probe-note', text: '绑定规则：每一行渲染时把稳定动作 ID 写入 data-action-id；点击事件只携带该 ID。数组下标（第 0 行、第 1 行）仅作诊断，绝不用于查动作。打开菜单后下方会给出「冻结行 ID vs 当前树同位置」对照。' }));
    return;
  }
  const frozenRows = menuRows(s.items, s.menuId).filter((r) => r.kind !== 'separator');
  const committedRows = menuRows(mirror.items, s.menuId).filter((r) => r.kind !== 'separator');
  const table = h('table', { class: 'probe-table' });
  table.append(h('thead', {}, h('tr', {},
    h('th', { text: '位置' }), h('th', { text: '冻结菜单行（点击权威 ID）' }),
    h('th', { text: '当前提交树同位置（下标错误对照）' }))));
  const tbody = h('tbody');
  frozenRows.forEach((r, i) => {
    const byIndex = committedRows[i] ? committedRows[i].id : '—';
    const differs = byIndex !== r.id;
    tbody.append(h('tr', {},
      h('td', { text: String(i) }),
      h('td', { class: 'good', text: r.id }),
      h('td', { class: differs ? 'bad' : '', text: byIndex + (differs ? '  ✗ 会误绑' : '  一致') })));
  });
  table.append(tbody);
  box.append(table);
  box.append(h('p', {
    class: 'probe-note',
    text: `菜单会话冻结于 v${s.frozenVersion}；提交树已到 v${mirror.version}。即使顺序变化，点击仍携带冻结行的稳定 ID，文档侧再按当前状态复核。`,
  }));
}

function refreshMenuFace() {
  renderMenuContext();
  renderMenuBar();
  renderDropdown();
  renderBindingProbe();
}

document.getElementById('dropdownStage').addEventListener('click', async (ev) => {
  const btn = ev.target.closest('button.menu-row');
  if (!btn) return;
  const session = mirror.openSession;
  if (!session) return;
  const row = { id: btn.dataset.actionId, index: Number(btn.dataset.index), enabled: !btn.disabled };

  if (!row.enabled) {
    appendMenuLog({ code: 'MENU_LOCAL_BLOCK', level: 'warn', message: `行 ${row.id} 当前 enabled=false，菜单侧阻止点击；文档侧 dispatch 仍会再次校验` });
    return;
  }

  let click;
  if (buggyToggle.checked) {
    // Deliberate counterexample mode: resolve by current array position.
    const currentRows = menuRows(mirror.items, session.menuId);
    const buggyRow = currentRows[row.index];
    const buggyId = buggyRow ? buggyRow.id : row.id;
    click = makeClick({
      docId: session.docId, bindingEpoch: session.bindingEpoch,
      menuSessionId: session.sessionId, frozenVersion: session.frozenVersion,
      actionId: buggyId, rowIndex: row.index, label: buggyRow?.label || null,
    });
    appendMenuLog({
      code: 'BUGGY_INDEX_BIND', level: 'bad',
      message: `错误对照模式：渲染位置 ${row.index} 的稳定 ID 是 ${row.id}，按下标查当前树得到 ${buggyId}，点击误携 ${buggyId}`,
    });
  } else {
    click = mirror.clickRow(row);
    appendMenuLog({
      code: 'CLICK_BOUND', level: 'info',
      message: `点击绑定稳定动作 ${click.actionId}（rowIndex=${click.rowIndex} 仅诊断），envelope ${click.id} 经 up 车道发往 Go`,
    });
  }

  // Real menus close on activation; the click is already in flight through Go.
  mirror.closeMenu('ACTIVATION');
  refreshMenuFace();

  try {
    const res = await postEnvelope('up', click);
    if (res.item && res.item.status === 'queued') {
      toast(`点击已在 Go up 车道排队（${res.item.id}）——到控制台释放它`, 'ok');
    }
  } catch (err) {
    toast(`点击发送失败: ${err.message}`, 'bad');
  }
});

// ---------------------------------------------------------------- bridge console

function appendTape(w) {
  tapeEntries.unshift(w);
  if (tapeEntries.length > 80) tapeEntries.pop();
  const ul = document.getElementById('eventTape');
  const env = w.envelope || {};
  const li = h('li', { class: w.lane === 'up' ? 'up' : '' },
    h('span', { class: 'seq', text: `#${w.bridgeSeq}` }),
    h('span', { class: 't', text: clock(w.releasedAt || w.receivedAt) }),
    document.createTextNode(`${w.lane} → ${envSummary(env)}`));
  ul.prepend(li);
  while (ul.children.length > 80) ul.lastChild.remove();
}

function renderLane(lane, data) {
  const container = document.querySelector(`.lane[data-lane="${lane}"] .queue-list`);
  if (!container) return;
  container.replaceChildren();
  for (const it of data.pending || []) {
    const li = h('li', { class: 'q-item status-queued' });
    const main = h('span', { class: 'q-main' },
      h('span', { class: 'q-kind ' + (it.kind || ''), text: it.kind || 'envelope' }),
      document.createTextNode(' ' + queueSummary(it)));
    const actions = h('span', { class: 'q-actions' },
      h('button', { type: 'button', 'data-q-release': '1', 'data-lane': lane, 'data-id': it.id, text: '释放' }),
      h('button', { type: 'button', class: 'btn-danger', 'data-q-drop': '1', 'data-lane': lane, 'data-id': it.id, text: '丢弃' }));
    li.append(main, h('span', { class: 'q-status queued', text: '排队中' }), actions);
    container.append(li);
  }
  if ((data.pending || []).length === 0) {
    container.append(h('li', { class: 'q-empty', text: data.mode === 'hold' ? 'hold 模式：新包将在此排队' : 'pass 模式：包到达即转发，无排队' }));
  }
  const hist = (data.history || []).slice(-8).reverse();
  if (hist.length) {
    container.append(h('li', { class: 'q-empty', text: '── 最近处理 ──' }));
    for (const it of hist) {
      container.append(h('li', { class: `q-item status-${it.status}` },
        h('span', { class: 'q-main' },
          h('span', { class: 'q-kind ' + (it.kind || ''), text: it.kind || 'env' }),
          document.createTextNode(' ' + queueSummary(it))),
        h('span', { class: `q-status ${it.status}`, text: it.status })));
    }
  }
  const badge = document.querySelector(`.lane[data-lane="${lane}"] .lane-badge`);
  if (badge) {
    badge.textContent = data.mode === 'hold' ? 'hold · 人为拦截' : 'pass · 直通';
    badge.className = 'lane-badge ' + data.mode;
  }
}

function queueSummary(it) {
  const bits = [it.docId || ''];
  if (it.kind === 'snapshot') bits.push(`v${it.version}`);
  if (it.kind === 'delta') bits.push(`base=${it.base} next=${it.next}`);
  if (it.kind === 'availability') bits.push('availability');
  if (it.kind === 'click') bits.push(`action=${it.actionId || '?'}`);
  if (it.kind === 'snapshot-request') bits.push(`have=v${it.haveVersion || 0}`);
  bits.push(it.id.slice(0, 18));
  return bits.filter(Boolean).join(' · ');
}

async function refreshChaos() {
  try {
    const st = await api('/api/chaos/state');
    renderLane('down', st.lanes.down);
    renderLane('up', st.lanes.up);
  } catch {
    setConn(false, '无法读取桥接状态');
  }
}

function buildLaneCards() {
  const root = document.getElementById('lanes');
  root.replaceChildren();
  for (const lane of ['down', 'up']) {
    const title = lane === 'down' ? 'down · 文档 → 菜单（结构/可用/快照）' : 'up · 菜单 → 文档（点击/快照请求）';
    const card = h('div', { class: 'lane', 'data-lane': lane });
    card.append(
      h('div', { class: 'lane-head' },
        h('h3', { text: title }),
        h('span', { class: 'lane-badge pass', text: 'pass · 直通' })),
      h('div', { class: 'lane-controls' },
        h('button', { type: 'button', 'data-lane-mode': 'hold', 'data-lane': lane, text: '暂停 Hold' }),
        h('button', { type: 'button', 'data-lane-mode': 'pass', 'data-lane': lane, text: '直通 Pass' }),
        h('button', { type: 'button', 'data-lane-release-all': '1', 'data-lane': lane, text: '按序全部释放' }),
        h('button', { type: 'button', class: 'btn-danger', 'data-lane-clear': '1', 'data-lane': lane, text: '清空队列' })),
      h('ul', { class: 'queue-list' }));
    root.append(card);
  }
}

document.getElementById('lanes').addEventListener('click', async (ev) => {
  const btn = ev.target.closest('button');
  if (!btn) return;
  const lane = btn.dataset.lane;
  try {
    if (btn.dataset.laneMode) {
      await api(`/api/chaos/lane/${lane}/mode`, { method: 'POST', body: JSON.stringify({ mode: btn.dataset.laneMode }) });
      toast(`${lane} 车道切换为 ${btn.dataset.laneMode}`);
    } else if (btn.dataset.laneReleaseAll) {
      const r = await api(`/api/chaos/lane/${lane}/release-all`, { method: 'POST' });
      toast(`${lane} 已按入队顺序释放 ${r.released.length} 个包`, 'ok');
    } else if (btn.dataset.laneClear) {
      await api(`/api/chaos/lane/${lane}/clear`, { method: 'POST' });
      toast(`${lane} 队列已清空`);
    } else if (btn.dataset.qRelease) {
      await api(`/api/chaos/lane/${lane}/release/${encodeURIComponent(btn.dataset.id)}`, { method: 'POST' });
      toast(`已释放 ${btn.dataset.id}（可观察乱序效果）`, 'ok');
    } else if (btn.dataset.qDrop) {
      await api(`/api/chaos/lane/${lane}/drop/${encodeURIComponent(btn.dataset.id)}`, { method: 'POST' });
      toast(`已丢弃 ${btn.dataset.id}（模拟断包）`, 'bad');
    }
    refreshChaos();
  } catch (err) {
    toast(`桥接操作失败: ${err.message}`, 'bad');
    refreshChaos();
  }
});

document.getElementById('resetChaos').addEventListener('click', async () => {
  try {
    await api('/api/chaos/reset', { method: 'POST' });
    document.getElementById('eventTape').replaceChildren();
    tapeEntries.length = 0;
    await refreshChaos();
    toast('桥接已重置：两车道 pass、队列与日志清空', 'ok');
  } catch (err) {
    toast(`重置失败: ${err.message}`, 'bad');
  }
});

// ---------------------------------------------------------------- boot

document.getElementById('addrText').textContent = BASE;
buildLaneCards();
renderDocFace();
refreshMenuFace();
refreshChaos();
setInterval(refreshChaos, 800);

connectSSE().then(async () => {
  setConn(true);
  try {
    // Initial publication: the active document (d1) sends its v1 snapshot.
    await postEnvelope('down', workspace.snapshotFor('d1'));
  } catch (err) {
    setConn(false, `初始快照发送失败: ${err.message}`);
  }
}).catch(() => setConn(false, 'SSE 连接失败'));
