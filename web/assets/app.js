// app.js — hand-written virtual component tree. No tree library: row
// flattening, windowing, focus and range selection are implemented here and in
// vtree.js.
import { call } from './api.js';
import { flatten, visibleRange, rangeBetween, nextVisible, prevVisible } from './vtree.js';

const ROW_HEIGHT = 28;
const OVERSCAN = 5;

const state = {
  roots: [],
  nodes: new Map(),
  pending: [],
  exported: null,
  expanded: new Set(),
  selected: new Set(), // multi-select highlight set (independent of intent)
  anchor: null,
  focus: null,
  scrollTop: 0,
  viewportH: 420,
  draftSpecs: new Map(), // token -> JSON text in the pending panel
};

const els = {};

async function refresh() {
  const s = await call('state');
  state.roots = s.roots;
  state.nodes = new Map(Object.entries(s.nodes));
  state.pending = s.pending;
  state.exported = s.export;
  // Keep expansion/selection positions across refreshes: ids are stable, so a
  // node that moved simply renders under its new parent at the same depth
  // geometry.
  for (const id of [...state.expanded]) {
    const n = state.nodes.get(id);
    if (!n || !n.hasChildren) state.expanded.delete(id);
  }
  // Go may encode empty slices as null; normalize the collections the UI
  // iterates over.
  for (const n of state.nodes.values()) {
    if (!Array.isArray(n.children)) n.children = [];
  }
  render();
}

function rows() {
  return flatten(state.nodes, state.roots, state.expanded);
}

function render() {
  const all = rows();
  const total = all.length;
  els.spacer.style.height = `${total * ROW_HEIGHT}px`;
  const { start, end } = visibleRange(total, state.scrollTop, state.viewportH, ROW_HEIGHT, OVERSCAN);
  const frag = document.createDocumentFragment();
  for (let i = start; i < end; i++) {
    const { id, depth } = all[i];
    frag.appendChild(renderRow(id, depth, i));
  }
  els.viewport.replaceChildren(frag);
  renderPending();
  renderExport();
}

function renderRow(id, depth, index) {
  const n = state.nodes.get(id);
  const row = document.createElement('div');
  row.className = 'row';
  row.setAttribute('role', 'treeitem');
  row.setAttribute('aria-level', String(depth + 1));
  row.style.top = `${index * ROW_HEIGHT}px`;
  row.style.height = `${ROW_HEIGHT}px`;
  if (state.focus === id) row.classList.add('focus');
  if (state.selected.has(id)) row.classList.add('selected');
  row.dataset.id = id;

  const indent = document.createElement('span');
  indent.className = 'indent';
  indent.style.width = `${depth * 18}px`;
  row.appendChild(indent);

  const twist = document.createElement('span');
  twist.className = 'twist';
  if (n.hasChildren) {
    twist.textContent = state.expanded.has(id) ? '▾' : '▸';
    twist.classList.add('twistable');
    twist.addEventListener('click', (e) => { e.stopPropagation(); toggleExpand(id); });
    row.setAttribute('aria-expanded', String(state.expanded.has(id)));
  }
  row.appendChild(twist);

  const box = document.createElement('span');
  box.className = `box state-${n.state}`;
  box.setAttribute('aria-checked', String(n.effectiveIntent === 'include'));
  box.setAttribute('aria-label', `selection ${n.state}`);
  box.textContent = { all: '✓', none: '', partial: '▭', unknown: '?' }[n.state];
  box.title = stateTitle(n.state);
  box.addEventListener('click', (e) => { e.stopPropagation(); toggleIntent(id, e.shiftKey); });
  row.appendChild(box);

  const label = document.createElement('span');
  label.className = 'label';
  label.textContent = n.name;
  row.appendChild(label);

  const kind = document.createElement('span');
  kind.className = 'kind';
  kind.textContent = n.kind;
  row.appendChild(kind);

  if (n.state === 'unknown') {
    const badge = document.createElement('span');
    badge.className = 'badge-unknown';
    badge.textContent = '未知范围';
    row.appendChild(badge);
  }
  if (!n.loaded && n.hasChildren) {
    const lazy = document.createElement('span');
    lazy.className = 'badge-lazy';
    lazy.textContent = '未加载';
    row.appendChild(lazy);
  }

  row.addEventListener('click', (e) => onRowClick(id, e));
  return row;
}

function stateTitle(s) {
  return { all: '全选', none: '未选', partial: '部分选', unknown: '未知：仍有未加载子孙，不能算作全选' }[s];
}

async function onRowClick(id, e) {
  state.focus = id;
  if (e.shiftKey && state.anchor) {
    const ids = rangeBetween(rows(), state.anchor, id);
    for (const x of ids) state.selected.add(x);
  } else if (e.ctrlKey || e.metaKey) {
    state.selected.has(id) ? state.selected.delete(id) : state.selected.add(id);
    state.anchor = id;
  } else {
    state.selected = new Set([id]);
    state.anchor = id;
  }
  render();
}

async function toggleIntent(id, shift) {
  const n = state.nodes.get(id);
  const targets = shift && state.anchor ? rangeBetween(rows(), state.anchor, id) : [id];
  const next = n.effectiveIntent === 'include' ? 'exclude' : 'include';
  for (const t of targets) await call('setIntent', { nodeId: t, intent: next });
  await refresh();
}

async function toggleExpand(id) {
  const n = state.nodes.get(id);
  if (state.expanded.has(id)) {
    state.expanded.delete(id);
    render();
    return;
  }
  state.expanded.add(id);
  render();
  if (!n.loaded && !state.pending.some((p) => p.nodeId === id && p.status === 'pending')) {
    await call('expand', { nodeId: id }); // reply stays held until the user releases it
    await refresh();
  }
}

function renderPending() {
  els.pending.replaceChildren();
  const open = state.pending.filter((p) => p.status === 'pending');
  if (!open.length) {
    els.pending.appendChild(div('hint', '没有挂起的子节点回复。展开未加载节点后，回复会暂停在这里。'));
    return;
  }
  for (const p of open) {
    const card = document.createElement('div');
    card.className = 'pending-card';
    const head = div('pending-head', `节点 ${p.nodeId} · 关系版本 ${p.relVersion} · 令牌 ${p.token}`);
    card.appendChild(head);
    if (!state.draftSpecs.has(p.token)) {
      state.draftSpecs.set(p.token, JSON.stringify(defaultSpecs(p.nodeId), null, 2));
    }
    const ta = document.createElement('textarea');
    ta.rows = 5;
    ta.value = state.draftSpecs.get(p.token);
    ta.addEventListener('input', () => state.draftSpecs.set(p.token, ta.value));
    card.appendChild(ta);
    const btns = document.createElement('div');
    btns.className = 'btn-row';
    btns.appendChild(button('释放回复（按版本挂载）', async () => {
      let specs;
      try { specs = JSON.parse(ta.value); } catch (e) { alert('子节点 JSON 解析失败: ' + e.message); return; }
      await call('resolve', { token: p.token, specs });
      const r = await call('release', { token: p.token });
      if (!r.attached) alert('回复已过期（关系版本不符），节点未被挂回旧父组件。');
      await refresh();
    }));
    btns.appendChild(button('拒绝回复（模拟加载失败）', async () => {
      await call('reject', { token: p.token });
      await refresh();
    }));
    card.appendChild(btns);
    els.pending.appendChild(card);
  }
}

function defaultSpecs(parentId) {
  const base = parentId === 'p'
    ? [
        { id: 'a', name: 'PaymentApi', kind: 'component', hasChildren: false },
        { id: 'b', name: 'LedgerWriter', kind: 'component', hasChildren: true },
      ]
    : parentId === 'q'
      ? [{ id: 'q1', name: 'QueryHandler', kind: 'component', hasChildren: false }]
      : [{ id: `${parentId}-child`, name: 'NewComponent', kind: 'component', hasChildren: false }];
  return base;
}

function renderExport() {
  const e = state.exported;
  if (!e) return;
  const lines = [];
  lines.push(`knownComplete=${e.knownComplete}（false 表示存在未枚举的未知子孙）`);
  lines.push(`intents: ${e.intents.map((i) => `${i.nodeId}=${i.intent}`).join(', ') || '（无显式意图）'}`);
  lines.push(`included(已知成员): ${e.included.map((m) => `${m.id}[${m.state}]`).join(', ') || '无'}`);
  lines.push(`excluded(已知成员): ${e.excluded.map((m) => m.id).join(', ') || '无'}`);
  lines.push(`unknownScopes: ${e.unknownScopes.map((u) => u.nodeId).join(', ') || '无'}`);
  els.exportView.textContent = lines.join('\n');
}

function div(cls, text) {
  const d = document.createElement('div');
  d.className = cls;
  d.textContent = text;
  return d;
}

function button(text, onClick) {
  const b = document.createElement('button');
  b.type = 'button';
  b.textContent = text;
  b.addEventListener('click', onClick);
  return b;
}

// ---- keyboard: arrows move focus, Shift+arrows extend the range, Space
// toggles intent, Left/Right collapse/expand, Home/End jump. ----
function onKey(e) {
  if (!state.focus) { state.focus = state.roots[0] ?? null; render(); return; }
  const all = rows();
  let handled = true;
  if (e.key === 'ArrowDown') {
    state.focus = nextVisible(all, state.focus);
    if (e.shiftKey) for (const x of rangeBetween(all, state.anchor, state.focus)) state.selected.add(x);
  } else if (e.key === 'ArrowUp') {
    state.focus = prevVisible(all, state.focus);
    if (e.shiftKey) for (const x of rangeBetween(all, state.anchor, state.focus)) state.selected.add(x);
  } else if (e.key === 'ArrowRight') {
    if (!state.expanded.has(state.focus)) toggleExpand(state.focus);
  } else if (e.key === 'ArrowLeft') {
    state.expanded.delete(state.focus);
  } else if (e.key === 'Home') {
    state.focus = all[0]?.id ?? state.focus;
  } else if (e.key === 'End') {
    state.focus = all[all.length - 1]?.id ?? state.focus;
  } else if (e.key === ' ') {
    toggleIntent(state.focus, e.shiftKey);
  } else if (e.key === 'Enter') {
    toggleExpand(state.focus);
  } else {
    handled = false;
  }
  if (handled) {
    e.preventDefault();
    ensureFocusVisible();
    render();
  }
}

function ensureFocusVisible() {
  const i = rows().findIndex((r) => r.id === state.focus);
  if (i < 0) return;
  const top = i * ROW_HEIGHT;
  const bottom = top + ROW_HEIGHT;
  if (top < state.scrollTop) els.scroller.scrollTop = top;
  else if (bottom > state.scrollTop + state.viewportH) els.scroller.scrollTop = bottom - state.viewportH;
  state.scrollTop = els.scroller.scrollTop;
}

// ---- reopen: snapshot in localStorage, restore on next load ----
async function saveReopen() {
  const snap = await call('snapshot');
  localStorage.setItem('componenttree-snapshot', JSON.stringify(snap));
  alert('已保存意图与已知结构。重新打开后将按原意图重新计算状态。');
}

async function restoreReopen() {
  const raw = localStorage.getItem('componenttree-snapshot');
  if (!raw) { alert('没有已保存的会话'); return; }
  await call('restore', JSON.parse(raw));
  await refresh();
}

// ---- guided scenarios mirroring materials/cases.json ----
async function scenarioNormal() {
  await call('seed');
  await call('setIntent', { nodeId: 'p', intent: 'include' });
  await call('expand', { nodeId: 'p' }); // held reply
  await refresh();
  alert('第1步：p 已选中但子节点未加载，状态应为「未知范围」而非全选。');
  const tok = (await call('state')).pending.find((x) => x.nodeId === 'p' && x.status === 'pending').token;
  await call('resolve', { token: tok, specs: defaultSpecs('p') });
  const r = await call('release', { token: tok });
  await refresh();
  alert(`第2步：回复释放（attached=${r.attached}），a、b 继承 p 的包含意图，p 变为全选。`);
}

async function scenarioCounterexample() {
  await scenarioNormal();
  await call('setIntent', { nodeId: 'a', intent: 'exclude' });
  await refresh();
  alert('a 明确排除、b 仍继承包含：a=未选，b=全选，p=部分选。');
}

async function scenarioRecovery() {
  await call('seed');
  await call('setIntent', { nodeId: 'p', intent: 'include' });
  await call('setIntent', { nodeId: 'q', intent: 'include' });
  await call('setIntent', { nodeId: 'x', intent: 'exclude' }); // 显式排除随节点保留
  const held = await call('expand', { nodeId: 'p' }); // p@old relationship reply
  await call('move', { nodeId: 'x', newParentId: 'q' });
  const r = await call('release', { token: held.token });
  await refresh();
  alert(`旧父组件回复释放结果 attached=${r.attached}（false=已过期，x 不会被挂回 p）；x 现位于 q 下，继承 q 的意图但保留自身 exclude。`);
}

async function moveFocused() {
  if (!state.focus) return;
  const target = prompt('把该节点移动到哪个父组件 ID？（留空 = 根）');
  if (target === null) return;
  await call('move', { nodeId: state.focus, newParentId: target || '' });
  await refresh();
}

function init() {
  els.scroller = document.getElementById('scroller');
  els.viewport = document.getElementById('viewport');
  els.spacer = document.getElementById('spacer');
  els.pending = document.getElementById('pending');
  els.exportView = document.getElementById('export');
  els.viewportH = els.scroller.clientHeight;
  els.scroller.addEventListener('scroll', () => {
    state.scrollTop = els.scroller.scrollTop;
    render();
  });
  window.addEventListener('resize', () => { state.viewportH = els.scroller.clientHeight; render(); });
  document.addEventListener('keydown', onKey);
  document.getElementById('btn-normal').addEventListener('click', scenarioNormal);
  document.getElementById('btn-counter').addEventListener('click', scenarioCounterexample);
  document.getElementById('btn-recovery').addEventListener('click', scenarioRecovery);
  document.getElementById('btn-export').addEventListener('click', refresh);
  document.getElementById('btn-save').addEventListener('click', saveReopen);
  document.getElementById('btn-restore').addEventListener('click', restoreReopen);
  document.getElementById('btn-move').addEventListener('click', moveFocused);
  refresh();
}

document.addEventListener('DOMContentLoaded', init);
