/* Native-browser hierarchical boolean module editor.
   No framework, no build step: plain DOM + SVG + fetch against the Go API. */
'use strict';

const SVG_NS = 'http://www.w3.org/2000/svg';
const $ = (id) => document.getElementById(id);
const nodeW = 132, nodeH = 64;

const state = {
  versions: {},          // fullID -> committed Version
  modules: [],           // [{moduleId, versions:[n...]}]
  draft: null,           // editable copy of a Version
  base: null,            // fullID the draft was opened from (or null for new)
  selected: null,        // {kind:'node'|'wire'|'port', ...}
  pending: null,         // pending wire source {node, port}
  rebindStaged: {},      // nodeId -> target fullID
};

// ---------- small helpers ----------
const clone = (o) => JSON.parse(JSON.stringify(o));
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const fullID = (moduleId, v) => `${moduleId}@${v}`;
const splitFull = (f) => { const i = f.lastIndexOf('@'); return [f.slice(0, i), Number(f.slice(i + 1))]; };
const uid = (prefix) => prefix + '_' + Math.random().toString(36).slice(2, 8);

async function api(path, body) {
  const res = await fetch(path, body === undefined
    ? { headers: { 'Content-Type': 'application/json' } }
    : { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) });
  const json = await res.json();
  if (!json.ok) throw json.error;
  return json.data;
}

function versionOf(f) { return state.versions[f]; }

// Pins of a node, resolved through the bound module version for instances.
function nodePins(node) {
  if (node.kind === 'gate') {
    const arity = node.gate === 'NOT' ? 1 : 2;
    const inputs = [];
    for (let i = 1; i <= arity; i++) inputs.push({ id: 'in' + i, dir: 'in' });
    return { inputs, outputs: [{ id: 'out', dir: 'out' }] };
  }
  const v = versionOf(node.moduleId) || { ports: [] };
  return {
    inputs: v.ports.filter((p) => p.dir === 'in').map((p) => ({ id: p.id, name: p.name, dir: 'in' })),
    outputs: v.ports.filter((p) => p.dir === 'out').map((p) => ({ id: p.id, name: p.name, dir: 'out' })),
  };
}

// ---------- library / selectors ----------
async function loadLibrary() {
  const data = await api('/api/library');
  state.versions = data.versions;
  state.modules = data.modules;
  renderLibrary();
  fillVersionSelects();
  renderInstanceSelect();
}

function allFullIDs() {
  return Object.keys(state.versions).sort();
}

function fillVersionSelects() {
  const opts = allFullIDs().map((f) => `<option value="${esc(f)}">${esc(f)}</option>`).join('');
  $('cmpOld').innerHTML = opts;
  $('cmpNew').innerHTML = opts;
  $('evalVersion').innerHTML = opts;
  if (state.base) { $('cmpOld').value = state.base; }
}

function renderInstanceSelect() {
  $('instanceSelect').innerHTML = allFullIDs()
    .map((f) => `<option value="${esc(f)}">${esc(f)}</option>`).join('');
}

function renderLibrary() {
  $('library').innerHTML = state.modules.map((m) => `
    <div class="mod">
      <div class="title">${esc(m.moduleId)}</div>
      ${m.versions.map((n) => `<span class="ver" data-open="${esc(fullID(m.moduleId, n))}">v${n}</span>`).join('')}
    </div>`).join('');
  $('library').querySelectorAll('[data-open]').forEach((el) =>
    el.addEventListener('click', () => openDraft(el.dataset.open)));
}

// ---------- draft editing ----------
function openDraft(f) {
  const v = state.versions[f];
  if (!v) return;
  state.draft = clone(v);
  state.base = f;
  state.selected = null;
  state.pending = null;
  state.rebindStaged = {};
  renderAll();
}

function newDraft() {
  const id = prompt('新模块 ID（英文标识）', 'mod' + (state.modules.length + 1));
  if (!id) return;
  state.draft = { moduleId: id.trim(), ports: [], nodes: [], wires: [] };
  state.base = null;
  state.selected = null;
  state.pending = null;
  state.rebindStaged = {};
  renderAll();
}

function addGate(gate) {
  if (!state.draft) return;
  state.draft.nodes.push({
    id: uid('g'), kind: 'gate', gate,
    pos: { x: 180 + Math.random() * 120, y: 120 + Math.random() * 120 },
  });
  renderAll();
}

function addPort(dir) {
  if (!state.draft) return;
  const n = state.draft.ports.filter((p) => p.dir === dir).length + 1;
  state.draft.ports.push({ id: uid('p'), name: dir + n, dir });
  renderAll();
}

function addInstance() {
  if (!state.draft) return;
  const f = $('instanceSelect').value;
  state.draft.nodes.push({
    id: uid('i'), kind: 'instance', moduleId: f,
    pos: { x: 200 + Math.random() * 120, y: 140 + Math.random() * 160 },
  });
  renderAll();
}

function deleteSelected() {
  const sel = state.selected;
  if (!sel || !state.draft) return;
  if (sel.kind === 'node') {
    state.draft.nodes = state.draft.nodes.filter((n) => n.id !== sel.id);
    state.draft.wires = state.draft.wires.filter((w) => w.srcNode !== sel.id && w.dstNode !== sel.id);
  } else if (sel.kind === 'wire') {
    state.draft.wires = state.draft.wires.filter((_, i) => i !== sel.index);
  } else if (sel.kind === 'port') {
    state.draft.ports = state.draft.ports.filter((p) => p.id !== sel.id);
    state.draft.wires = state.draft.wires.filter((w) =>
      !(w.srcNode === '' && w.srcPort === sel.id) && !(w.dstNode === '' && w.dstPort === sel.id));
  }
  state.selected = null;
  renderAll();
}

async function commitDraft() {
  clearProblems();
  try {
    const saved = await api('/api/commit', { version: state.draft });
    await loadLibrary();
    openDraft(fullID(saved.moduleId, saved.version));
    showOk(`已提交不可变版本 ${saved.moduleId}@${saved.version}；旧实例的绑定不受影响。`);
  } catch (e) { showProblems(e); }
}

// ---------- wires ----------
function pinPoint(node, port, isOutput) {
  const pins = nodePins(node);
  const list = isOutput ? pins.outputs : pins.inputs;
  const idx = Math.max(0, list.findIndex((p) => p.id === port));
  const step = nodeH / (list.length + 1);
  const x = node.pos.x + (isOutput ? nodeW : 0);
  return { x, y: node.pos.y + step * (idx + 1) };
}

function boundaryPoint(portId) {
  const p = state.draft.ports.find((q) => q.id === portId);
  const sameDir = state.draft.ports.filter((q) => q.dir === p.dir);
  const idx = sameDir.findIndex((q) => q.id === portId);
  const width = Math.max(900, ...state.draft.nodes.map((n) => n.pos.x + nodeW + 160));
  return { x: p.dir === 'in' ? 36 : width - 36, y: 70 + idx * 56, width };
}

function endpointPoint(ep) {
  if (ep.node === '') return boundaryPoint(ep.port);
  const node = state.draft.nodes.find((n) => n.id === ep.node);
  return pinPoint(node, ep.port, ep.isOutput);
}

function clickPin(node, port, isOutput) {
  if (!state.pending) {
    if (!isOutput) return; // wires start on an output pin
    state.pending = { node, port };
  } else {
    if (isOutput) { state.pending = null; renderCanvas(); return; } // cancel
    const wire = { srcNode: state.pending.node, srcPort: state.pending.port, dstNode: node, dstPort: port };
    if (node === state.pending.node && state.pending.node !== '') { state.pending = null; renderCanvas(); return; }
    state.draft.wires = state.draft.wires.filter((w) => !(w.dstNode === node && w.dstPort === port));
    state.draft.wires.push(wire);
    state.pending = null;
  }
  renderCanvas();
}

// ---------- rendering ----------
function renderAll() {
  renderMeta();
  renderCanvas();
  renderInspector();
  renderRebindPanel();
}

function renderMeta() {
  if (!state.draft) { $('draftMeta').textContent = '尚未打开模块'; $('draftStatus').textContent = ''; return; }
  $('draftMeta').innerHTML = `模块 <b>${esc(state.draft.moduleId)}</b>，草稿基于
    <b>${state.base ? esc(state.base) : '新模块'}</b>，端口 ${state.draft.ports.length} 个，节点 ${state.draft.nodes.length} 个`;
  $('draftStatus').textContent = '布局坐标只影响显示，不参与求值与比较';
}

function el(name, attrs = {}, children = []) {
  const e = document.createElementNS(SVG_NS, name);
  for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v);
  children.forEach((c) => e.appendChild(c));
  return e;
}

function renderCanvas() {
  const svg = $('canvas');
  svg.innerHTML = '';
  if (!state.draft) return;
  const width = Math.max(900, ...state.draft.nodes.map((n) => n.pos.x + nodeW + 200));
  const height = Math.max(560, ...state.draft.nodes.map((n) => n.pos.y + nodeH + 120),
    state.draft.ports.length * 60 + 120);
  svg.setAttribute('viewBox', `0 0 ${width} ${height}`);

  // boundary ports
  for (const p of state.draft.ports) {
    const pt = boundaryPoint(p.id);
    const g = el('g', { class: 'node-box' + (state.selected?.kind === 'port' && state.selected.id === p.id ? ' selected' : '') });
    g.appendChild(el('rect', { x: pt.x - 30, y: pt.y - 16, width: 60, height: 26, rx: 12,
      fill: p.dir === 'in' ? '#e7f0ff' : '#eafaf0', stroke: '#7c8aa5' }));
    const t = el('text', { x: pt.x, y: pt.y + 2, 'text-anchor': 'middle', class: 'boundary-port' });
    t.textContent = p.name;
    g.appendChild(t);
    const pin = el('circle', { cx: pt.x + (p.dir === 'in' ? 30 : -30), cy: pt.y, r: 5, class: 'pin' });
    pin.addEventListener('click', (ev) => { ev.stopPropagation(); state.selected = { kind: 'port', id: p.id }; renderAll(); });
    g.appendChild(pin);
    const hit = el('circle', { cx: pt.x + (p.dir === 'in' ? 30 : -30), cy: pt.y, r: 11, 'fill': 'transparent' });
    hit.addEventListener('click', (ev) => { ev.stopPropagation(); clickPin('', p.id, p.dir === 'in' ? false : true); });
    g.appendChild(hit);
    svg.appendChild(g);
  }

  // wires first, behind nodes
  state.draft.wires.forEach((w, index) => {
    const a = endpointPoint({ node: w.srcNode, port: w.srcPort, isOutput: true });
    const b = endpointPoint({ node: w.dstNode, port: w.dstPort, isOutput: false });
    const dx = Math.max(40, Math.abs(b.x - a.x) / 2);
    const d = `M ${a.x} ${a.y} C ${a.x + dx} ${a.y}, ${b.x - dx} ${b.y}, ${b.x} ${b.y}`;
    const path = el('path', { d, class: 'wire' + (state.selected?.kind === 'wire' && state.selected.index === index ? ' selected' : '') });
    path.addEventListener('click', (ev) => { ev.stopPropagation(); state.selected = { kind: 'wire', index }; renderInspector(); renderCanvas(); });
    svg.appendChild(path);
  });

  // nodes
  for (const node of state.draft.nodes) {
    const g = el('g', { class: `node-box ${node.kind}` + (state.selected?.kind === 'node' && state.selected.id === node.id ? ' selected' : '') });
    g.appendChild(el('rect', { x: node.pos.x, y: node.pos.y, width: nodeW, height: nodeH, class: 'box' }));
    const title = el('text', { x: node.pos.x + 10, y: node.pos.y + 22, class: 'node-label' });
    title.textContent = node.kind === 'gate' ? node.gate : splitFull(node.moduleId)[0];
    g.appendChild(title);
    const sub = el('text', { x: node.pos.x + 10, y: node.pos.y + 40, class: 'node-sub' });
    sub.textContent = node.kind === 'gate' ? node.id : node.moduleId + ' · ' + node.id;
    g.appendChild(sub);

    const pins = nodePins(node);
    [...pins.inputs.map((p) => ({ p, out: false })), ...pins.outputs.map((p) => ({ p, out: true }))].forEach(({ p, out }) => {
      const pt = pinPoint(node, p.id, out);
      const c = el('circle', { cx: pt.x, cy: pt.y, r: 5,
        class: 'pin' + (state.pending?.node === node.id && state.pending?.port === p.id ? ' pending' : '') });
      c.addEventListener('click', (ev) => { ev.stopPropagation(); clickPin(node.id, p.id, out); });
      g.appendChild(c);
      const lab = el('text', { x: pt.x + (out ? 8 : -8), y: pt.y + 3,
        'text-anchor': out ? 'start' : 'end', class: 'pin-label' });
      lab.textContent = p.name || p.id;
      g.appendChild(lab);
    });

    g.addEventListener('click', (ev) => { ev.stopPropagation(); state.selected = { kind: 'node', id: node.id }; renderAll(); });
    enableDrag(g, node);
    svg.appendChild(g);
  }
}

function enableDrag(g, node) {
  let start = null;
  g.addEventListener('mousedown', (ev) => {
    if (ev.target.classList.contains('pin')) return;
    start = { x: ev.clientX, y: ev.clientY, pos: { ...node.pos } };
    const move = (me) => {
      if (!start) return;
      node.pos.x = Math.max(90, start.pos.x + me.clientX - start.x);
      node.pos.y = Math.max(30, start.pos.y + me.clientY - start.y);
      renderCanvas();
    };
    const up = () => { start = null; window.removeEventListener('mousemove', move); window.removeEventListener('mouseup', up); };
    window.addEventListener('mousemove', move);
    window.addEventListener('mouseup', up);
  });
}

// ---------- inspector ----------
function renderInspector() {
  const box = $('inspector');
  $('btnDelete').hidden = !state.selected;
  if (!state.selected || !state.draft) { box.innerHTML = '<span class="muted">点击节点 / 连线 / 端口查看</span>'; return; }
  const sel = state.selected;
  if (sel.kind === 'node') {
    const n = state.draft.nodes.find((x) => x.id === sel.id);
    box.innerHTML = `
      <div>节点 ID：<span class="kv">${esc(n.id)}</span></div>
      <div>类型：${n.kind === 'gate' ? '门 ' + esc(n.gate) : '实例 → ' + esc(n.moduleId)}</div>
      <div class="muted">实例版本在下方“换版”面板通过原子提交修改</div>`;
  } else if (sel.kind === 'port') {
    const p = state.draft.ports.find((x) => x.id === sel.id);
    box.innerHTML = `
      <div>稳定 ID：<span class="kv">${esc(p.id)}</span>（跨版本不变）</div>
      <label>显示名 <input type="text" id="portName" value="${esc(p.name)}"></label>
      <div>方向：${p.dir === 'in' ? '输入' : '输出'}</div>`;
    $('portName').addEventListener('input', (e) => { p.name = e.target.value; renderLibrary(); });
  } else if (sel.kind === 'wire') {
    const w = state.draft.wires[sel.index];
    box.innerHTML = `<div class="kv">${esc(w.srcNode || '#')}.${esc(w.srcPort)} → ${esc(w.dstNode || '#')}.${esc(w.dstPort)}</div>`;
  }
}

// ---------- atomic rebind panel ----------
function renderRebindPanel() {
  const panel = $('rebindList');
  if (!state.draft) { panel.innerHTML = '<span class="muted">草稿中的实例会列在这里</span>'; return; }
  const insts = state.draft.nodes.filter((n) => n.kind === 'instance');
  if (!insts.length) { panel.innerHTML = '<span class="muted">当前草稿没有实例</span>'; return; }
  panel.innerHTML = insts.map((n) => {
    const [modId] = splitFull(n.moduleId);
    const targets = state.modules.find((m) => m.moduleId === modId)?.versions || [];
    const staged = state.rebindStaged[n.id] || n.moduleId;
    return `<div class="instance-row">
      <div><b>${esc(n.id)}</b> <span class="muted">当前 ${esc(n.moduleId)}</span></div>
      <select data-node="${esc(n.id)}">
        ${targets.map((v) => `<option value="${esc(fullID(modId, v))}" ${fullID(modId, v) === staged ? 'selected' : ''}>${esc(fullID(modId, v))}</option>`).join('')}
      </select></div>`;
  }).join('');
  panel.querySelectorAll('select').forEach((s) =>
    s.addEventListener('change', () => { state.rebindStaged[s.dataset.node] = s.value; }));
}

// Rebind runs against the committed base revision. If the draft carries other
// unsaved edits, refuse rather than silently dropping them.
function draftDriftedFromBase() {
  if (!state.base) return true;
  const base = versionOf(state.base);
  const norm = (v) => JSON.stringify({
    ports: v.ports.map((p) => [p.id, p.name, p.dir]),
    nodes: v.nodes.map((n) => [n.id, n.kind, n.gate || '', n.moduleId || '']),
    wires: v.wires.map((w) => [w.srcNode, w.srcPort, w.dstNode, w.dstPort]),
  });
  return norm(base) !== norm(state.draft);
}

async function submitRebind() {
  clearProblems();
  if (!state.base) { showProblems({ problems: [{ code: 'rebind.no_base', message: '请先从一个已提交版本打开草稿，再进行换版' }] }); return; }
  if (draftDriftedFromBase()) {
    showProblems({ problems: [{ code: 'rebind.dirty_draft', message: '草稿相对已打开版本有其他未提交改动；请先提交或放弃这些改动，再做整次换版' }] });
    return;
  }
  const [modId, ver] = splitFull(state.base);
  const current = Object.fromEntries(state.draft.nodes.filter((n) => n.kind === 'instance').map((n) => [n.id, n.moduleId]));
  const changes = Object.entries(state.rebindStaged).filter(([id, f]) => current[id] !== f)
    .map(([nodeId, f]) => ({ nodeId, fullId: f }));
  if (!changes.length) { showProblems({ problems: [{ code: 'rebind.empty', message: '没有暂存的换版改动' }] }); return; }
  try {
    const saved = await api('/api/rebind', { moduleId: modId, version: ver, changes });
    await loadLibrary();
    openDraft(fullID(saved.moduleId, saved.version));
    showOk(`换版整次提交成功 → ${saved.moduleId}@${saved.version}；未列入的实例保持旧版绑定。`);
  } catch (e) { showProblems(e); renderAll(); }
}

// ---------- compare ----------
async function runCompare() {
  clearProblems();
  const box = $('compareResult');
  box.innerHTML = '比较中…';
  try {
    const r = await api('/api/compare', { old: $('cmpOld').value, new: $('cmpNew').value });
    if (!r.compatible) { box.innerHTML = `<span class="pill bad">接口不兼容</span><div class="muted">${esc(r.reason)}</div>`; return; }
    if (r.equivalent) {
      box.innerHTML = `<span class="pill good">等价</span>
        <div>已检查输入数：<b>${r.checked}</b> / 2<sup>${r.inputOrder.length}</sup></div>
        <div class="muted">输入位序（按端口 ID）：${r.inputOrder.map((b) => esc(b.portId)).join(' · ')}</div>`;
      return;
    }
    const vec = r.counterexample.map((b) => b.bit).join('');
    box.innerHTML = `
      <span class="pill bad">不等价</span>
      <div>已检查输入数：<b>${r.checked}</b></div>
      <div>字典序最小反例：<span class="vec">${vec}</span></div>
      <table class="kv">${r.counterexample.map((b) =>
        `<tr><td>${esc(b.portId)}</td><td>${esc(b.name || '')}</td><td><b>${b.bit}</b></td></tr>`).join('')}</table>
      <div>第一个不同输出（按端口 ID 排序）：<b class="kv">${esc(r.firstDiffOutput)}</b></div>
      <div>旧版输出 <span class="val-${Number(r.oldOutputs[r.firstDiffOutput])}">${Number(r.oldOutputs[r.firstDiffOutput])}</span>
           新版输出 <span class="val-${Number(r.newOutputs[r.firstDiffOutput])}">${Number(r.newOutputs[r.firstDiffOutput])}</span></div>
      <details open><summary>旧版层级路径</summary>${renderTrace(r.oldTrace)}</details>
      <details open><summary>新版层级路径</summary>${renderTrace(r.newTrace)}</details>`;
  } catch (e) { box.innerHTML = ''; showProblems(e); }
}

function renderTrace(node) {
  if (!node) return '';
  const path = node.path?.length ? node.path.join(' → ') : '根模块';
  const inner = `
    <summary>
      <span class="val-${Number(node.value)}">${Number(node.value)}</span>
      ${esc(node.label)} <span class="muted">[${esc(path)}] 引脚 ${esc(node.pin)}</span>
    </summary>`;
  const kids = (node.children || []).map(renderTrace).join('');
  return `<ul class="trace"><details>${inner}${kids}</details></ul>`;
}

// ---------- single-vector eval ----------
function renderEvalInputs() {
  const f = $('evalVersion').value;
  const v = state.versions[f];
  if (!v) { $('evalInputs').innerHTML = ''; return; }
  $('evalInputs').innerHTML = v.ports.filter((p) => p.dir === 'in')
    .map((p) => `<label class="kv">${esc(p.name)} (${esc(p.id)})
      <select data-port="${esc(p.id)}"><option value="false">0</option><option value="true">1</option></select></label>`).join('');
}

async function runEval() {
  const input = {};
  $('evalInputs').querySelectorAll('select').forEach((s) => { input[s.dataset.port] = s.value === 'true'; });
  try {
    const r = await api('/api/eval', { full: $('evalVersion').value, input });
    $('evalResult').innerHTML =
      `<div>输出：${Object.entries(r.outputs).sort().map(([k, v]) =>
        `<span class="kv">${esc(k)}=<span class="val-${Number(v)}">${Number(v)}</span></span>`).join(' · ')}</div>
       <details><summary>层级求值帧（${r.frames.length}）</summary>
       ${r.frames.map((fr) => `<div class="kv"><b>${esc(fr.fullId)}</b> [${(fr.path || []).join('→') || '根'}]
         ${Object.entries(fr.values).map(([k, v]) => `${esc(k)}=${Number(v)}`).join(' ')}</div>`).join('')}</details>`;
  } catch (e) { showProblems(e); }
}

// ---------- problems ----------
function showProblems(err) {
  const list = err?.problems || [{ code: err?.code || 'error', message: err?.message || String(err) }];
  $('problems').innerHTML = list.map((p) =>
    `<div class="problem"><b>${esc(p.code)}</b>：${esc(p.message)}</div>`).join('');
}
function showOk(msg) { $('problems').innerHTML = `<div class="ok">${esc(msg)}</div>`; }
function clearProblems() { $('problems').innerHTML = ''; }

// ---------- wire up controls ----------
document.querySelectorAll('[data-gate]').forEach((b) => b.addEventListener('click', () => addGate(b.dataset.gate)));
$('btnAddInPort').addEventListener('click', () => addPort('in'));
$('btnAddOutPort').addEventListener('click', () => addPort('out'));
$('btnAddInstance').addEventListener('click', addInstance);
$('btnNewModule').addEventListener('click', newDraft);
$('btnReload').addEventListener('click', () => state.base ? openDraft(state.base) : renderAll());
$('btnDelete').addEventListener('click', deleteSelected);
$('btnCommit').addEventListener('click', commitDraft);
$('btnRebind').addEventListener('click', submitRebind);
$('btnCompare').addEventListener('click', runCompare);
$('btnEval').addEventListener('click', runEval);
$('evalVersion').addEventListener('change', renderEvalInputs);
$('btnReset').addEventListener('click', async () => { await api('/api/reset', {}); await loadLibrary(); state.draft = null; state.base = null; renderAll(); });
$('canvas').addEventListener('click', () => { state.selected = null; renderAll(); });

loadLibrary().catch((e) => showProblems(e));
