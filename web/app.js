'use strict';
/* 层级布尔模块编辑器 —— 原生浏览器 JS，无框架、无外部依赖。
 * 权威语义（校验/换版事务/穷举比较/求值）全部由 Go 后端实现，
 * 本文件负责文档状态、SVG 画布交互与结果展示。 */

// ---------------- 常量与工具 ----------------
const PORT_W = 158, PORT_H = 42;
const GATE_W = 104, GATE_H = 58;
const INST_W = 214;
const PIN_Y0 = 52, ROW_H = 27;
const GATE_KINDS = ['AND', 'OR', 'NOT', 'XOR'];
const KIND_CN = { AND: '与 AND', OR: '或 OR', NOT: '非 NOT', XOR: '异或 XOR' };
const NODE_KIND_CN = {
  'output-port': '输出端口', 'input-port': '输入端口', gate: '基本门', instance: '层级实例', port: '端口',
};

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));
const uid = (p = 'id') => p + '_' + Math.random().toString(36).slice(2, 9);
const cloneDoc = o => JSON.parse(JSON.stringify(o));
// Go 对 nil 切片会序列化为 null；在状态边界统一成空数组，保证渲染/遍历稳健。
function normalizeProject(p) {
  if (!p || !p.modules) return p;
  for (const m of Object.values(p.modules)) {
    const normV = (v) => {
      if (!v) return;
      v.ports = v.ports || [];
      v.gates = v.gates || [];
      v.instances = v.instances || [];
      v.wires = v.wires || [];
    };
    normV(m.draft);
    (m.versions || []).forEach(normV);
    m.versions = m.versions || [];
  }
  return p;
}
const esc = s => String(s == null ? '' : s).replace(/[&<>"']/g, c =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const trunc = (s, n) => { s = String(s ?? ''); return s.length > n ? s.slice(0, n - 1) + '…' : s; };
const sortedKeys = m => Object.keys(m || {}).sort();
const gatePins = kind => (kind === 'NOT' ? ['in'] : ['in1', 'in2']);
const dirCN = d => (d === 'in' ? '输入' : '输出');

let toastTimer = null;
function toast(msg, kind = '') {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast show' + (kind ? ' ' + kind : '');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.className = 'toast'; }, 3600);
}

async function postJSON(path, body) {
  const r = await fetch(path, {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body),
  });
  let j = null;
  try { j = await r.json(); } catch { /* 非 JSON */ }
  if (!r.ok) throw new Error(j?.error || ('HTTP ' + r.status));
  return j;
}

// ---------------- 全局状态 ----------------
let P = null;                 // 工程文档（与 Go Project 同构）
let curMod = null;            // 当前编辑的模块 ID
let sel = null;               // {type:'node', kind:'port'|'gate'|'instance', id} | {type:'wire', id}
let tab = 'props';
let dirty = false;
let issues = [];              // 最近一次引擎返回的问题
let bannerKind = null;        // 'issues' | 'ok' | null
let issueNodeIds = new Set();
let issueWireIds = new Set();
const ui = { switchMsg: null, commitIssues: null };
const cmp = { moduleId: null, a: '', b: '', result: null, issues: null };
const sim = { inputs: {}, result: null, moduleId: null };

// 拖拽中的临时状态
let wireDrag = null;
let nodeDrag = null;

// ---------------- 文档辅助 ----------------
function mod() { return P.modules[curMod]; }
function draft() { return mod().draft; }
function committedVersions(m) { return (m?.versions || []).slice().sort((x, y) => (x.seq ?? 0) - 0); }
function latestVersion(m) { const vs = m?.versions || []; return vs.length ? vs[vs.length - 1] : null; }
function boundVersion(inst) {
  const m = P.modules[inst.moduleId];
  return m ? (m.versions.find(v => v.id === inst.versionId) || null) : null;
}
function selectedInstance() {
  if (!sel || sel.type !== 'node' || sel.kind !== 'instance') return null;
  return draft().instances.find(i => i.id === sel.id) || null;
}
function setSaveState(cls, text) {
  const el = $('#saveState');
  el.className = 'save-state ' + cls;
  el.textContent = text;
}
function markDirty() {
  dirty = true;
  setSaveState('dirty', '有未保存的本地修改');
}

// ---------------- 几何与引脚解析（与 Go 引擎同构，仅用于渲染/交互） ----------------
function instSize(inst) {
  const bv = boundVersion(inst);
  const ports = bv ? bv.ports : [];
  const ins = ports.filter(p => p.dir === 'in');
  const outs = ports.filter(p => p.dir === 'out');
  const rows = Math.max(ins.length, outs.length, 1);
  const h = PIN_Y0 + (rows - 1) * ROW_H + 20;
  return { w: INST_W, h, ins, outs };
}

function layout(v) {
  const inPorts = v.ports.filter(p => p.dir === 'in');
  const outPorts = v.ports.filter(p => p.dir === 'out');
  const portPos = {};
  inPorts.forEach((p, i) => {
    const cy = 72 + i * 64;
    portPos[p.id] = { box: { x: 24, y: cy - PORT_H / 2, w: PORT_W, h: PORT_H }, dot: { x: 24 + PORT_W, y: cy } };
  });
  let right = 430;
  for (const g of v.gates) right = Math.max(right, g.x + GATE_W + 70);
  for (const inst of v.instances) right = Math.max(right, inst.x + instSize(inst).w + 70);
  const outX = right;
  outPorts.forEach((p, i) => {
    const cy = 72 + i * 64;
    portPos[p.id] = { box: { x: outX, y: cy - PORT_H / 2, w: PORT_W, h: PORT_H }, dot: { x: outX, y: cy } };
  });
  const W = outX + PORT_W + 40;
  let H = 150;
  for (const list of [inPorts, outPorts]) list.forEach((_, i) => { H = Math.max(H, 72 + i * 64 + 44); });
  for (const g of v.gates) H = Math.max(H, g.y + GATE_H + 60);
  for (const inst of v.instances) H = Math.max(H, inst.y + instSize(inst).h + 60);
  return { portPos, outX, W, H: Math.max(H, 420) };
}

function pinGeometry(v, refIn, L) {
  // 连线引用的线上格式是小写 {node, pin}（与 Go JSON tag 一致）；兼容大写写法。
  const ref = { node: refIn.node ?? refIn.Node, pin: refIn.pin ?? refIn.Pin };
  const pp = L.portPos[ref.node];
  if (pp) {
    const pt = v.ports.find(p => p.id === ref.node);
    return { x: pp.dot.x, y: pp.dot.y, role: pt && pt.dir === 'in' ? 'src' : 'sink' };
  }
  const g = v.gates.find(x => x.id === ref.node);
  if (g) {
    if (ref.pin === 'out') return { x: g.x + GATE_W, y: g.y + GATE_H / 2, role: 'src' };
    const pins = gatePins(g.kind);
    const idx = pins.indexOf(ref.pin);
    const y = g.y + (pins.length === 1 ? GATE_H / 2 : idx === 0 ? 20 : 40);
    return { x: g.x, y, role: 'sink' };
  }
  const inst = v.instances.find(x => x.id === ref.node);
  if (inst) {
    const bv = boundVersion(inst);
    const pt = bv ? bv.ports.find(p => p.id === ref.pin) : null;
    const { ins, outs } = instSize(inst);
    const rowList = pt && pt.dir === 'out' ? outs : ins;
    const idx = Math.max(0, rowList.findIndex(p => p.id === ref.pin));
    const cy = inst.y + PIN_Y0 + idx * ROW_H;
    return { x: pt && pt.dir === 'out' ? inst.x + INST_W : inst.x, y: cy, role: pt && pt.dir === 'out' ? 'src' : 'sink' };
  }
  return null;
}

function wirePath(a, b) {
  const dx = Math.max(48, Math.abs(b.x - a.x) * 0.5);
  return `M ${a.x.toFixed(1)} ${a.y.toFixed(1)} C ${(a.x + dx).toFixed(1)} ${a.y.toFixed(1)}, ${(b.x - dx).toFixed(1)} ${b.y.toFixed(1)}, ${b.x.toFixed(1)} ${b.y.toFixed(1)}`;
}

function evtSVG(e) {
  const svg = $('#canvas');
  const pt = svg.createSVGPoint();
  pt.x = e.clientX; pt.y = e.clientY;
  const ctm = svg.getScreenCTM();
  if (!ctm) return { x: e.clientX, y: e.clientY };
  const p = pt.matrixTransform(ctm.inverse());
  return { x: p.x, y: p.y };
}

// ---------------- 画布渲染 ----------------
function renderCanvas() {
  const svg = $('#canvas');
  if (!P || !mod()) return;
  const v = draft();
  const L = layout(v);
  const parts = [];
  svg.setAttribute('width', L.W);
  svg.setAttribute('height', L.H);
  svg.setAttribute('viewBox', `0 0 ${L.W} ${L.H}`);

  // 连线（先画，压在节点下）
  for (const w of v.wires) {
    const a = pinGeometry(v, w.from, L);
    const b = pinGeometry(v, w.to, L);
    if (!a || !b) continue;
    const d = wirePath(a, b);
    const cls = ['wire-group'];
    if (sel?.type === 'wire' && sel.id === w.id) cls.push('selected');
    if (issueWireIds.has(w.id)) cls.push('has-issue');
    parts.push(`<g class="${cls.join(' ')}" data-wire-id="${esc(w.id)}">
      <path class="wire-hit" d="${d}" style="pointer-events:stroke"/>
      <path class="wire-line" d="${d}"/>
    </g>`);
  }

  // 端口节点
  for (const p of v.ports) {
    const pp = L.portPos[p.id];
    const isIn = p.dir === 'in';
    const pinId = isIn ? 'out' : 'in';
    const selected = sel?.type === 'node' && sel.id === p.id;
    const issue = issueNodeIds.has(p.id);
    parts.push(`<g class="node-group ${selected ? 'selected' : ''} ${issue ? 'has-issue' : ''}" data-node-kind="port" data-node-id="${esc(p.id)}">
      <rect class="node-box" x="${pp.box.x}" y="${pp.box.y}" width="${PORT_W}" height="${PORT_H}" rx="9"
        fill="${isIn ? '#eff6ff' : '#fffbeb'}" stroke="${isIn ? '#3b82f6' : '#d97706'}"/>
      <text class="port-name" x="${pp.box.x + 12}" y="${pp.box.y + 18}">${esc(trunc(p.name || p.id, 16))}</text>
      <text class="port-id" x="${pp.box.x + 12}" y="${pp.box.y + 34}">${esc(p.id)} · ${dirCN(p.dir)}</text>
      <circle class="pin-dot" data-pin="1" data-node="${esc(p.id)}" data-pinid="${pinId}"
        cx="${pp.dot.x}" cy="${pp.dot.y}" r="7" fill="${isIn ? '#16a34a' : '#dc2626'}" stroke="#ffffff" stroke-width="2"/>
    </g>`);
  }

  // 门节点
  for (const g of v.gates) {
    const selected = sel?.type === 'node' && sel.kind === 'gate' && sel.id === g.id;
    const issue = issueNodeIds.has(g.id);
    let pins = '';
    for (const pin of gatePins(g.kind)) {
      const geo = pinGeometry(v, { node: g.id, pin }, L);
      pins += `<circle class="pin-dot" data-pin="1" data-node="${esc(g.id)}" data-pinid="${pin}"
        cx="${geo.x}" cy="${geo.y}" r="6.5" fill="#dc2626" stroke="#ffffff" stroke-width="2"/>`;
    }
    const out = pinGeometry(v, { node: g.id, pin: 'out' }, L);
    pins += `<circle class="pin-dot" data-pin="1" data-node="${esc(g.id)}" data-pinid="out"
      cx="${out.x}" cy="${out.y}" r="6.5" fill="#16a34a" stroke="#ffffff" stroke-width="2"/>`;
    parts.push(`<g class="node-group ${selected ? 'selected' : ''} ${issue ? 'has-issue' : ''}" data-node-kind="gate" data-node-id="${esc(g.id)}">
      <rect class="node-box" x="${g.x}" y="${g.y}" width="${GATE_W}" height="${GATE_H}" rx="10" fill="#ffffff" stroke="#64748b"/>
      <text class="node-id-mini" x="${g.x + 9}" y="${g.y + 15}">${esc(trunc(g.id, 12))}</text>
      <text class="gate-kind" x="${g.x + GATE_W / 2}" y="${g.y + 42}" text-anchor="middle">${esc(g.kind)}</text>
      ${pins}
    </g>`);
  }

  // 实例节点
  for (const inst of v.instances) {
    const { w: iw, h: ih, ins, outs } = instSize(inst);
    const bv = boundVersion(inst);
    const selected = sel?.type === 'node' && sel.kind === 'instance' && sel.id === inst.id;
    const issue = issueNodeIds.has(inst.id);
    let pinEls = '';
    ins.forEach((pt, i) => {
      const cy = inst.y + PIN_Y0 + i * ROW_H;
      pinEls += `<circle class="pin-dot" data-pin="1" data-node="${esc(inst.id)}" data-pinid="${esc(pt.id)}"
        cx="${inst.x}" cy="${cy}" r="6.5" fill="#dc2626" stroke="#ffffff" stroke-width="2"/>
        <text class="inst-port" x="${inst.x + 14}" y="${cy + 4}">${esc(trunc(pt.name || pt.id, 13))}</text>`;
    });
    outs.forEach((pt, i) => {
      const cy = inst.y + PIN_Y0 + i * ROW_H;
      pinEls += `<circle class="pin-dot" data-pin="1" data-node="${esc(inst.id)}" data-pinid="${esc(pt.id)}"
        cx="${inst.x + iw}" cy="${cy}" r="6.5" fill="#16a34a" stroke="#ffffff" stroke-width="2"/>
        <text class="inst-port" text-anchor="end" x="${inst.x + iw - 14}" y="${cy + 4}">${esc(trunc(pt.name || pt.id, 13))}</text>`;
    });
    const binding = bv ? `${inst.moduleId}@${inst.versionId}` : `${inst.moduleId}@${inst.versionId}（缺失）`;
    parts.push(`<g class="node-group ${selected ? 'selected' : ''} ${issue ? 'has-issue' : ''}" data-node-kind="instance" data-node-id="${esc(inst.id)}">
      <rect class="node-box" x="${inst.x}" y="${inst.y}" width="${iw}" height="${ih}" rx="10" fill="#f5f3ff" stroke="#7c3aed"/>
      <path d="M ${inst.x + 10} ${inst.y + 34} L ${inst.x + iw - 10} ${inst.y + 34}" stroke="#ddd6fe" stroke-width="1.5"/>
      <text class="inst-label" x="${inst.x + 11}" y="${inst.y + 16}">${esc(trunc(inst.label || inst.id, 22))}</text>
      <text class="inst-bind" x="${inst.x + 11}" y="${inst.y + 29}">${esc(binding)}</text>
      ${pinEls}
    </g>`);
  }

  // 拉线预览
  if (wireDrag && wireDrag.cur) {
    const d = wirePath(wireDrag, wireDrag.cur);
    parts.push(`<path class="temp-wire" d="${d}"/>`);
  }

  svg.innerHTML = parts.join('');
}

// ---------------- 画布交互（连线 / 拖动 / 选择） ----------------
$('#canvas').addEventListener('pointerdown', (e) => {
  if (!P) return;
  const pinEl = e.target.closest?.('[data-pin]');
  if (pinEl) { beginWire(pinEl, e); return; }
  const wireEl = e.target.closest?.('[data-wire-id]');
  if (wireEl) {
    sel = { type: 'wire', id: wireEl.dataset.wireId };
    renderCanvas(); renderRight();
    return;
  }
  const nodeEl = e.target.closest?.('[data-node-kind]');
  if (nodeEl) {
    const kind = nodeEl.dataset.nodeKind;
    const id = nodeEl.dataset.nodeId;
    sel = { type: 'node', kind, id };
    beginNodeDrag(kind, id, e);
    renderCanvas(); renderRight();
    return;
  }
  sel = null;
  renderCanvas(); renderRight();
});

function beginWire(pinEl, e) {
  e.preventDefault();
  const ref = { node: pinEl.dataset.node, pin: pinEl.dataset.pinid };
  const L = layout(draft());
  const geo = pinGeometry(draft(), ref, L);
  if (!geo) { toast('无法解析该引脚', 'error'); return; }
  const cur = evtSVG(e);
  wireDrag = { ref, role: geo.role, x: geo.x, y: geo.y, cur };
  renderCanvas();

  const move = (ev) => { wireDrag.cur = evtSVG(ev); renderCanvas(); };
  const up = (ev) => {
    window.removeEventListener('pointermove', move);
    window.removeEventListener('pointerup', up);
    const targetEl = document.elementFromPoint(ev.clientX, ev.clientY)?.closest?.('[data-pin]');
    const start = wireDrag;
    wireDrag = null;
    renderCanvas();
    if (!targetEl) return;
    const targetRef = { node: targetEl.dataset.node, pin: targetEl.dataset.pinid };
    if (targetRef.node === start.ref.node && targetRef.pin === start.ref.pin) return;
    const tGeo = pinGeometry(draft(), targetRef, layout(draft()));
    if (!tGeo) return;
    let from, to;
    if (start.role === 'src' && tGeo.role === 'sink') { from = start.ref; to = targetRef; }
    else if (start.role === 'sink' && tGeo.role === 'src') { from = targetRef; to = start.ref; }
    else { toast('连接被拒绝：必须把驱动端（绿点）连到输入端（红点）', 'error'); return; }
    addWire(from, to);
  };
  window.addEventListener('pointermove', move);
  window.addEventListener('pointerup', up);
}

function addWire(from, to) {
  const v = draft();
  // 每个消费引脚恰一条线：替换已有驱动线（与 Go 校验的唯一驱动约束一致）。
  const before = v.wires.length;
  v.wires = v.wires.filter(w => !(w.to.node === to.node && w.to.pin === to.pin));
  v.wires.push({ id: uid('w'), from, to });
  markDirty();
  issues = []; issueNodeIds.clear(); issueWireIds.clear(); bannerKind = null;
  renderCanvas(); renderSidebar(); renderRight(); renderBanner();
  toast(before !== v.wires.length ? '已接线（该输入原有连线被替换）' : '已接线');
}

function beginNodeDrag(kind, id, e) {
  const v = draft();
  let node = null;
  if (kind === 'gate') node = v.gates.find(g => g.id === id);
  else if (kind === 'instance') node = v.instances.find(i => i.id === id);
  else return; // 端口位置自动布局，不可拖动
  if (!node) return;
  const start = evtSVG(e);
  const orig = { x: node.x, y: node.y };
  let moved = false;
  const move = (ev) => {
    const p = evtSVG(ev);
    const dx = p.x - start.x, dy = p.y - start.y;
    if (Math.abs(dx) + Math.abs(dy) > 2) moved = true;
    node.x = Math.max(0, Math.round((orig.x + dx) * 10) / 10);
    node.y = Math.max(0, Math.round((orig.y + dy) * 10) / 10);
    renderCanvas();
  };
  const up = () => {
    window.removeEventListener('pointermove', move);
    window.removeEventListener('pointerup', up);
    if (moved) markDirty();
  };
  window.addEventListener('pointermove', move);
  window.addEventListener('pointerup', up);
}

window.addEventListener('keydown', (e) => {
  const tag = (document.activeElement?.tagName || '').toLowerCase();
  if (tag === 'input' || tag === 'select' || tag === 'textarea' || document.activeElement?.isContentEditable) return;
  if (e.key === 'Delete' || e.key === 'Backspace') {
    if (sel) { e.preventDefault(); deleteSelection(); }
  }
});

function deleteSelection() {
  if (!sel) return;
  const v = draft();
  if (sel.type === 'wire') {
    v.wires = v.wires.filter(w => w.id !== sel.id);
  } else if (sel.kind === 'port') {
    const id = sel.id;
    v.ports = v.ports.filter(p => p.id !== id);
    v.wires = v.wires.filter(w => w.from.node !== id && w.to.node !== id);
  } else if (sel.kind === 'gate') {
    const id = sel.id;
    v.gates = v.gates.filter(g => g.id !== id);
    v.wires = v.wires.filter(w => w.from.node !== id && w.to.node !== id);
  } else if (sel.kind === 'instance') {
    const id = sel.id;
    v.instances = v.instances.filter(i => i.id !== id);
    v.wires = v.wires.filter(w => w.from.node !== id && w.to.node !== id);
  }
  sel = null;
  markDirty();
  renderAll();
  toast('已删除选中对象及其相连连线');
}

// ---------------- 工具栏动作 ----------------
$('#toolbar').addEventListener('click', (e) => {
  const btn = e.target.closest('[data-act]');
  if (!btn) return;
  const act = btn.dataset.act;
  if (act === 'addPort') addPort(btn.dataset.dir);
  else if (act === 'addGate') addGate(btn.dataset.kind);
  else if (act === 'addInstance') addInstance();
  else if (act === 'validate') runValidate();
  else if (act === 'deleteSelected') deleteSelection();
});

function addPort(dir) {
  const m = mod();
  if (curMod === P.rootModuleId && dir === 'in' && m.draft.ports.filter(p => p.dir === 'in').length >= 12) {
    toast('根模块输入最多 12 位', 'error'); return;
  }
  const n = m.draft.ports.filter(p => p.dir === dir).length + 1;
  const p = { id: uid('p'), name: (dir === 'in' ? '输入' : '输出') + n, dir };
  m.draft.ports.push(p);
  sel = { type: 'node', kind: 'port', id: p.id };
  markDirty(); renderAll();
}

function addGate(kind) {
  const n = draft().gates.length;
  const g = { id: uid('g'), kind, x: 280 + (n % 4) * 36, y: 110 + (n % 5) * 44 };
  draft().gates.push(g);
  sel = { type: 'node', kind: 'gate', id: g.id };
  markDirty(); renderAll();
}

function addInstance() {
  const mid = $('#addModuleSelect').value;
  const m = P.modules[mid];
  const lv = latestVersion(m);
  if (!lv) { toast(`模块 ${mid} 还没有已提交版本，请先在「版本」页提交`, 'error'); return; }
  const n = draft().instances.length + 1;
  const inst = {
    id: uid('u'), label: `实例 ${n}`, moduleId: mid, versionId: lv.id,
    x: 300 + (n % 3) * 30, y: 120 + (n % 4) * 60,
  };
  draft().instances.push(inst);
  sel = { type: 'node', kind: 'instance', id: inst.id };
  markDirty(); renderAll();
  toast(`已放置实例 ${inst.id}，绑定 ${mid}@${lv.id}`);
}

// ---------------- 侧边栏 ----------------
$('#sidebar').addEventListener('click', (e) => {
  const card = e.target.closest('[data-module-id]');
  if (card) { selectModule(card.dataset.moduleId); return; }
  const btn = e.target.closest('[data-act]');
  if (btn && btn.dataset.act === 'newModule') newModule();
});

function selectModule(id) {
  if (!P.modules[id]) return;
  curMod = id; sel = null;
  sim.result = null; sim.moduleId = null;
  renderAll();
}

function newModule() {
  const name = window.prompt('新模块的显示名称：', '新模块');
  if (name == null) return;
  const mid = uid('m');
  const pi = uid('p'), po = uid('p'), g = uid('g');
  P.modules[mid] = {
    id: mid, name: name.trim() || mid, seq: 0, versions: [],
    draft: {
      id: 'draft', label: '',
      ports: [
        { id: pi, name: '输入', dir: 'in' },
        { id: po, name: '输出', dir: 'out' },
      ],
      gates: [{ id: g, kind: 'NOT', x: 260, y: 130 }],
      instances: [],
      wires: [
        { id: uid('w'), from: { node: pi, pin: 'out' }, to: { node: g, pin: 'in' } },
        { id: uid('w'), from: { node: g, pin: 'out' }, to: { node: po, pin: 'in' } },
      ],
    },
  };
  curMod = mid; sel = null; dirty = true;
  setSaveState('dirty', '有未保存的本地修改');
  renderAll(); setTab('versions');
  toast('新模块草稿已含一个 NOT 示例电路；提交版本后即可被其他模块实例化');
}

function renderSidebar() {
  const list = $('#moduleList');
  const ids = Object.keys(P.modules).sort((a, b) => {
    if (a === P.rootModuleId) return -1;
    if (b === P.rootModuleId) return 1;
    return (P.modules[a].name || a).localeCompare(P.modules[b].name || b, 'zh');
  });
  list.innerHTML = `<button class="btn btn-sm" data-act="newModule" type="button" style="margin-bottom:2px">＋ 新建模块（草稿）</button>` + ids.map(id => {
    const m = P.modules[id];
    const isRoot = id === P.rootModuleId;
    const chips = m.versions.map(v => `<span class="vchip ${isRoot ? 'root' : ''}">${esc(v.id)}</span>`).join('')
      || '<span class="vchip">仅草稿</span>';
    return `<button class="module-card ${id === curMod ? 'active' : ''}" data-module-id="${esc(id)}" type="button">
      <div class="mc-name">${esc(m.name)} ${isRoot ? '<span class="root-badge">ROOT</span>' : ''}</div>
      <div class="mc-id">${esc(m.id)} · 输入 ${m.draft.ports.filter(p => p.dir === 'in').length} / 输出 ${m.draft.ports.filter(p => p.dir === 'out').length}</div>
      <div class="mc-versions">${chips}</div>
    </button>`;
  }).join('');
  const sel2 = $('#addModuleSelect');
  const prev = sel2.value;
  sel2.innerHTML = Object.values(P.modules)
    .filter(m => m.versions.length > 0)
    .map(m => `<option value="${esc(m.id)}">${esc(m.name)}（最新 ${esc(latestVersion(m).id)}）</option>`).join('');
  if (prev && P.modules[prev] && P.modules[prev].versions.length) sel2.value = prev;
}

// ---------------- 右侧面板（标签页） ----------------
$('#tabs').addEventListener('click', (e) => {
  const b = e.target.closest('.tab');
  if (b) setTab(b.dataset.tab);
});
function setTab(t) {
  tab = t;
  $$('.tab').forEach(b => b.classList.toggle('active', b.dataset.tab === t));
  renderRight();
  if (t === 'sim') runSim();
}

$('#tabBody').addEventListener('click', async (e) => {
  const btn = e.target.closest('[data-act]');
  if (!btn) return;
  const act = btn.dataset.act;
  try {
    if (act === 'switchVersion') await doSwitch();
    else if (act === 'commitVersion') await doCommit();
    else if (act === 'runCompare') await runCompare();
    else if (act === 'runSim') await runSim();
    else if (act === 'toggleSim') {
      sim.inputs[btn.dataset.id] = sim.inputs[btn.dataset.id] ? 0 : 1;
      renderRight();
    } else if (act === 'locateNode') locateNode(btn.dataset.kind, btn.dataset.id);
  } catch (err) { toast(err.message || String(err), 'error'); }
});

$('#tabBody').addEventListener('input', (e) => {
  const f = e.target.dataset.field;
  if (!f || !sel || sel.type !== 'node') return;
  applyField(f, e.target.value);
});
$('#tabBody').addEventListener('change', (e) => {
  if (e.target.id === 'cmpModule') { syncCompareSelects(e.target.value); return; }
  const f = e.target.dataset.field;
  if (!f || !sel || sel.type !== 'node') return;
  applyField(f, e.target.value);
});

function applyField(f, value) {
  const v = draft();
  if (sel.kind === 'port') {
    const p = v.ports.find(x => x.id === sel.id);
    if (!p) return;
    if (f === 'portName') p.name = value;
    if (f === 'portDir') { p.dir = value === 'out' ? 'out' : 'in'; toast('端口方向已修改；旧连线可能方向不符，请运行校验或换版检查', 'warn'); }
  } else if (sel.kind === 'gate') {
    const g = v.gates.find(x => x.id === sel.id);
    if (!g) return;
    if (f === 'gateKind') {
      g.kind = value;
      const pins = new Set(gatePins(value));
      v.wires = v.wires.filter(w => !(w.to.node === g.id && !pins.has(w.to.pin)));
    }
  } else if (sel.kind === 'instance') {
    const inst = v.instances.find(x => x.id === sel.id);
    if (!inst) return;
    if (f === 'instLabel') inst.label = value;
    if (f === 'instModule') {
      inst.moduleId = value;
      const lv = latestVersion(P.modules[value]);
      inst.versionId = lv ? lv.id : '';
      ui.switchMsg = null;
    }
  }
  markDirty();
  renderCanvas();
  if (f !== 'portName') renderRight();
}

function locateNode(kind, id) {
  sel = { type: 'node', kind, id };
  setTab('props');
  renderCanvas();
}

function renderRight() {
  const body = $('#tabBody');
  if (!P) { body.innerHTML = ''; return; }
  if (tab === 'props') body.innerHTML = renderProps();
  else if (tab === 'versions') body.innerHTML = renderVersions();
  else if (tab === 'compare') body.innerHTML = renderCompare();
  else if (tab === 'sim') body.innerHTML = renderSim();
  else if (tab === 'check') body.innerHTML = renderCheck();
}

function renderProps() {
  if (!sel) return renderOverview();
  if (sel.type === 'wire') return renderWireProps();
  if (sel.kind === 'port') return renderPortProps();
  if (sel.kind === 'gate') return renderGateProps();
  return renderInstanceProps();
}

function renderOverview() {
  const m = mod();
  const v = m.draft;
  const isRoot = curMod === P.rootModuleId;
  const inN = v.ports.filter(p => p.dir === 'in').length;
  return `
    <div class="section-title">模块概览 ${isRoot ? '<span class="badge violet">ROOT 根模块</span>' : ''}</div>
    <dl class="kv">
      <dt>显示名</dt><dd>${esc(m.name)}</dd>
      <dt>稳定 ID</dt><dd><code>${esc(m.id)}</code></dd>
      <dt>输入位数</dt><dd>${inN}${isRoot ? ' / 上限 12' : ''}</dd>
      <dt>端口 / 门 / 实例 / 线</dt><dd>${v.ports.length} / ${v.gates.length} / ${v.instances.length} / ${v.wires.length}</dd>
      <dt>已提交版本</dt><dd>${m.versions.length} 个：${m.versions.map(x => `<code>${esc(x.id)}</code>`).join(' ') || '无'}</dd>
    </dl>
    <p class="muted">点击画布中的端口、门或实例可编辑属性；从引脚圆点拖动即可连线。所有输入引脚必须恰接一条线，电路必须无环。</p>
    <div class="section-title">草稿中的实例绑定</div>
    ${v.instances.length ? v.instances.map(i => `
      <div class="bind-row">
        <span>${esc(i.label || i.id)} <code>${esc(i.id)}</code></span>
        <span class="badge violet">${esc(i.moduleId)}@${esc(i.versionId)}</span>
        <button class="btn btn-sm" data-act="locateNode" data-kind="instance" data-id="${esc(i.id)}" type="button">定位</button>
      </div>`).join('') : '<p class="muted">暂无实例。用顶部「添加实例」实例化其他模块的已提交版本。</p>'}
  `;
}

function renderPortProps() {
  const p = draft().ports.find(x => x.id === sel.id);
  if (!p) return renderOverview();
  return `
    <div class="section-title">端口</div>
    <dl class="kv">
      <dt>稳定 ID</dt><dd><code>${esc(p.id)}</code><br><span class="muted">ID 跨版本稳定，是连接与比较的唯一身份；改名不影响连线。</span></dd>
    </dl>
    <label class="field"><span>显示名（可改）</span>
      <input class="input" data-field="portName" value="${esc(p.name)}" placeholder="${esc(p.id)}"></label>
    <label class="field"><span>方向</span>
      <select class="select" data-field="portDir">
        <option value="in" ${p.dir === 'in' ? 'selected' : ''}>输入（模块外部 → 内部）</option>
        <option value="out" ${p.dir === 'out' ? 'selected' : ''}>输出（内部 → 模块外部）</option>
      </select></label>
    <button class="btn btn-danger-ghost btn-sm" data-act="deleteSelected" type="button">删除端口及其全部连线</button>
  `;
}

function renderGateProps() {
  const g = draft().gates.find(x => x.id === sel.id);
  if (!g) return renderOverview();
  return `
    <div class="section-title">基本门</div>
    <dl class="kv"><dt>稳定 ID</dt><dd><code>${esc(g.id)}</code></dd></dl>
    <label class="field"><span>门类型（仅四种基本门）</span>
      <select class="select" data-field="gateKind">
        ${GATE_KINDS.map(k => `<option value="${k}" ${g.kind === k ? 'selected' : ''}>${KIND_CN[k]}</option>`).join('')}
      </select></label>
    <p class="muted">${g.kind === 'NOT' ? 'NOT 为单输入门。' : `${g.kind} 为双输入门（in1/in2）。`} 切换类型时，已不存在的输入引脚连线会被移除。</p>
    <button class="btn btn-danger-ghost btn-sm" data-act="deleteSelected" type="button">删除门及其连线</button>
  `;
}

function renderInstanceProps() {
  const inst = draft().instances.find(x => x.id === sel.id);
  if (!inst) return renderOverview();
  const targetMod = P.modules[inst.moduleId];
  const versions = targetMod ? targetMod.versions : [];
  const msg = ui.switchMsg;
  return `
    <div class="section-title">层级实例</div>
    <dl class="kv">
      <dt>实例 ID</dt><dd><code>${esc(inst.id)}</code></dd>
      <dt>当前绑定</dt><dd><span class="badge violet">${esc(inst.moduleId)}@${esc(inst.versionId)}</span></dd>
    </dl>
    <label class="field"><span>实例显示名</span>
      <input class="input" data-field="instLabel" value="${esc(inst.label || '')}" placeholder="${esc(inst.id)}"></label>
    <label class="field"><span>引用模块</span>
      <select class="select" data-field="instModule">
        ${Object.values(P.modules).map(m => `<option value="${esc(m.id)}" ${m.id === inst.moduleId ? 'selected' : ''}>${esc(m.name)}（${esc(m.id)}）</option>`).join('')}
      </select></label>

    <div class="section-title">给该实例换版（整次事务）</div>
    <p class="muted">先检查目标版本与全局连线：<b>删除稳定端口、端口方向不符、新输入悬空、层级/组合环</b> 任一问题都会阻止整次提交——绑定与所有连线保持原样，不会只更新一半。</p>
    <label class="field"><span>目标版本（${esc(inst.moduleId)}）</span>
      <select class="select" id="switchVersionSelect">
        ${versions.length ? versions.map(v => `<option value="${esc(v.id)}" ${v.id === inst.versionId ? 'selected' : ''}>${esc(v.id)} · ${esc(v.label || v.note || '')}</option>`).join('')
          : '<option value="">（该模块尚无已提交版本）</option>'}
      </select></label>
    <button class="btn btn-primary" data-act="switchVersion" type="button" ${versions.length ? '' : 'disabled'}>检查兼容性与全局连线，并原子换版</button>
    ${msg ? (msg.ok
      ? `<div class="alert ok">✅ 换版成功：<b>${esc(inst.id)}</b> 已绑定 <code>${esc(inst.moduleId)}@${esc(msg.target)}</code>；其他实例的绑定不受影响。</div>`
      : `<div class="alert error"><b>换版已阻止，文档未改动：</b><ul>${(msg.issues || []).slice(0, 8).map(i => `<li><code>${esc(i.code)}</code> ${esc(i.message)}</li>`).join('')}</ul></div>`)
      : ''}
  `;
}

function renderWireProps() {
  const w = draft().wires.find(x => x.id === sel.id);
  if (!w) return renderOverview();
  const L = layout(draft());
  const a = pinGeometry(draft(), w.from, L);
  const b = pinGeometry(draft(), w.to, L);
  const desc = r => {
    const nodeId = r.node ?? r.Node;
    const pinId = r.pin ?? r.Pin;
    const g = draft().gates.find(x => x.id === nodeId);
    const p = draft().ports.find(x => x.id === nodeId);
    const inst = draft().instances.find(x => x.id === nodeId);
    if (p) return `端口 ${p.name || p.id}（${p.id}）/ ${pinId}`;
    if (g) return `门 ${g.kind} ${g.id} / ${pinId}`;
    if (inst) return `实例 ${inst.label || inst.id}（${inst.moduleId}@${inst.versionId}）/ 端口 ${pinId}`;
    return `${nodeId}/${pinId}`;
  };
  return `
    <div class="section-title">连线</div>
    <dl class="kv">
      <dt>连线 ID</dt><dd><code>${esc(w.id)}</code></dd>
      <dt>驱动端 From</dt><dd>${esc(desc(w.from))}</dd>
      <dt>消费端 To</dt><dd>${esc(desc(w.to))}</dd>
      <dt>坐标</dt><dd>${a ? `(${a.x.toFixed(0)}, ${a.y.toFixed(0)})` : '?'} → ${b ? `(${b.x.toFixed(0)}, ${b.y.toFixed(0)})` : '?'}</dd>
    </dl>
    <p class="muted">每条连线从驱动引脚（绿点）指向输入引脚（红点）；每个输入引脚恰好一条驱动线。</p>
    <button class="btn btn-danger-ghost btn-sm" data-act="deleteSelected" type="button">删除连线</button>
  `;
}

function renderVersions() {
  const m = mod();
  const rows = m.versions.slice().reverse().map(v => `
    <div class="version-row">
      <div class="vr-head">
        <span class="vr-id">${esc(v.id)}</span>
        <span class="badge ${v.id === m.versions[m.versions.length - 1].id ? 'green' : 'gray'}">${v.id === m.versions[m.versions.length - 1].id ? '最新' : '历史'}</span>
      </div>
      <div class="vr-note">${esc(v.label || '')}${v.note ? ' — ' + esc(v.note) : ''}</div>
      <div class="vr-meta">端口 ${v.ports.length} ｜ 门 ${v.gates.length} ｜ 实例 ${v.instances.length} ｜ 连线 ${v.wires.length}（不可变快照）</div>
    </div>`).join('');
  return `
    <div class="section-title">版本管理</div>
    <p class="muted">画布编辑的是 <code>draft</code> 草稿。提交时 Go 引擎先做完整闭包校验（连线/悬空/方向/依赖环），通过后才固化为新的不可变版本；已绑定旧版的实例不会被自动改写。</p>
    <label class="field" style="margin-top:10px"><span>版本说明（可选）</span>
      <input class="input" id="commitNote" placeholder="例如：把 U_new 换成 XOR 版">
    </label>
    <button class="btn btn-primary" data-act="commitVersion" type="button">校验并提交草稿为新版本</button>
    ${ui.commitIssues ? `<div class="alert error"><b>提交被阻止：</b><ul>${ui.commitIssues.slice(0, 8).map(i => `<li><code>${esc(i.code)}</code> ${esc(i.message)}</li>`).join('')}</ul></div>` : ''}
    <div class="section-title">已提交版本（${m.versions.length}）</div>
    ${rows || '<p class="muted">还没有已提交版本。</p>'}
    <div class="section-title">草稿中的实例绑定</div>
    ${m.draft.instances.map(i => `
      <div class="bind-row">
        <span>${esc(i.label || i.id)} <code>${esc(i.id)}</code></span>
        <span class="badge violet">${esc(i.moduleId)}@${esc(i.versionId)}</span>
        <button class="btn btn-sm" data-act="locateNode" data-kind="instance" data-id="${esc(i.id)}" type="button">定位</button>
      </div>`).join('') || '<p class="muted">无实例。</p>'}
  `;
}

async function doCommit() {
  const note = $('#commitNote')?.value || '';
  const btn = $('[data-act="commitVersion"]');
  if (btn) { btn.disabled = true; btn.textContent = '校验中…'; }
  try {
    const res = await postJSON('/api/commit', { project: P, moduleId: curMod, note });
    if (!res.ok) {
      ui.commitIssues = res.issues || [];
      setIssues(res.issues || []);
      renderRight(); renderBanner();
      toast('提交被阻止，请查看问题列表', 'error');
      return;
    }
    P = normalizeProject(res.project);
    ui.commitIssues = null; issues = []; issueNodeIds.clear(); issueWireIds.clear(); bannerKind = null;
    dirty = false;
    setSaveState('saved', '已提交并保存到服务器');
    renderAll(); renderBanner();
    const m = P.modules[curMod];
    toast(`已提交新版本 ${m.versions[m.versions.length - 1].id}`, 'success');
  } finally {
    const b = $('[data-act="commitVersion"]');
    if (b) { b.disabled = false; b.textContent = '校验并提交草稿为新版本'; }
  }
}

async function doSwitch() {
  const inst = selectedInstance();
  const selEl = $('#switchVersionSelect');
  if (!inst || !selEl || !selEl.value) { toast('请先在画布选中一个实例并选择目标版本', 'error'); return; }
  const target = selEl.value;
  const btn = $('[data-act="switchVersion"]');
  if (btn) { btn.disabled = true; btn.innerHTML = '<span class="spinner"></span> 检查中…'; }
  try {
    const res = await postJSON('/api/switch', {
      project: P, moduleId: curMod, instanceId: inst.id, versionId: target,
    });
    if (!res.ok) {
      ui.switchMsg = { ok: false, issues: res.issues || [] };
      setIssues(res.issues || []);
      renderRight(); renderBanner(); renderCanvas();
      toast('换版被整次阻止：' + ((res.issues[0]?.message) || '校验失败'), 'error');
      return;
    }
    P = normalizeProject(res.project);
    ui.switchMsg = { ok: true, target };
    issues = []; issueNodeIds.clear(); issueWireIds.clear(); bannerKind = null;
    dirty = false;
    setSaveState('saved', '换版已提交并保存到服务器');
    renderAll(); renderBanner();
    toast(`实例 ${inst.id} 已原子换版到 ${inst.moduleId}@${target}`, 'success');
  } finally {
    const b = $('[data-act="switchVersion"]');
    if (b) { b.disabled = false; b.textContent = '检查兼容性与全局连线，并原子换版'; }
  }
}

// ---------------- 比较页 ----------------
function cmpModuleOptions(selectedId) {
  return Object.values(P.modules).map(m =>
    `<option value="${esc(m.id)}" ${m.id === selectedId ? 'selected' : ''}>${esc(m.name)}（${esc(m.id)}）</option>`).join('');
}
function cmpVersionOptions(mid, selectedId) {
  const m = P.modules[mid];
  if (!m) return '';
  return m.versions.map(v => `<option value="${esc(v.id)}" ${v.id === selectedId ? 'selected' : ''}>${esc(v.id)} · ${esc(v.label || '')}</option>`).join('');
}
function syncCompareSelects(mid) {
  cmp.moduleId = mid;
  const m = P.modules[mid];
  const a = $('#cmpA'), b = $('#cmpB');
  if (!m || !a || !b) return;
  a.innerHTML = cmpVersionOptions(mid, m.versions[0]?.id);
  b.innerHTML = cmpVersionOptions(mid, m.versions[m.versions.length - 1]?.id);
  cmp.a = m.versions[0]?.id || ''; cmp.b = m.versions[m.versions.length - 1]?.id || '';
}

function renderCompare() {
  const mid = cmp.moduleId || curMod || P.rootModuleId;
  if (!cmp.moduleId) cmp.moduleId = mid;
  const m = P.modules[mid];
  const aSel = cmp.a || m?.versions[0]?.id || '';
  const bSel = cmp.b || m?.versions[m.versions.length - 1]?.id || '';
  return `
    <div class="section-title">根版本等价比较</div>
    <p class="muted">按<b>稳定端口 ID</b> 对齐两个版本（显示名/画布排列不参与），输入位序按 ID 字典序固定、0&lt;1，穷举全部 <code>2^k</code> 组；输出同样按 ID 排序取首个差异。要求两版输入/输出 ID 集合完全相同，否则返回接口不兼容。</p>
    <div class="compare-grid" style="grid-template-columns:1fr">
      <label class="field"><span>比较模块（默认为根模块）</span>
        <select class="select" id="cmpModule" data-field="cmpModule">${cmpModuleOptions(mid)}</select></label>
      <div class="compare-grid">
        <label class="field"><span>版本 A（修改前）</span>
          <select class="select" id="cmpA">${cmpVersionOptions(mid, aSel)}</select></label>
        <label class="field"><span>版本 B（修改后）</span>
          <select class="select" id="cmpB">${cmpVersionOptions(mid, bSel)}</select></label>
      </div>
    </div>
    <button class="btn btn-primary" data-act="runCompare" type="button">按端口 ID 枚举并比较</button>
    <div id="cmpResult">${renderCompareResult()}</div>
  `;
}

async function runCompare(silent = false) {
  let mid, a, b;
  const mEl = $('#cmpModule'), aEl = $('#cmpA'), bEl = $('#cmpB');
  if (mEl && aEl && bEl) {
    mid = mEl.value; a = aEl.value; b = bEl.value;
    cmp.moduleId = mid; cmp.a = a; cmp.b = b;
  } else {
    mid = cmp.moduleId || P.rootModuleId;
    const m = P.modules[mid];
    a = cmp.a || m.versions[0]?.id;
    b = cmp.b || m.versions[m.versions.length - 1]?.id;
    cmp.moduleId = mid; cmp.a = a; cmp.b = b;
  }
  if (!a || !b) { if (!silent) toast('该模块需要至少两个已提交版本才能比较', 'error'); return; }
  if (!silent) {
    const btn = $('[data-act="runCompare"]');
    if (btn) { btn.disabled = true; btn.innerHTML = '<span class="spinner"></span> 枚举中…'; }
  }
  try {
    const res = await postJSON('/api/compare', { project: P, moduleId: mid, a, b });
    if (!res.ok) { cmp.result = null; cmp.issues = res.issues || []; }
    else { cmp.result = res.result; cmp.issues = null; }
    if (tab === 'compare') renderRight();
    if (!silent) {
      if (cmp.issues) toast('比较失败：接口不兼容或电路校验未通过', 'error');
      else if (cmp.result.equivalent) toast(`等价：已检查 ${cmp.result.checked} 组输入`, 'success');
      else toast(`不等价：最小反例 ${cmp.result.counterexample.vector}`, 'error');
    }
  } catch (err) {
    cmp.result = null; cmp.issues = [{ code: 'request_error', message: err.message }];
    if (tab === 'compare') renderRight();
    if (!silent) toast(err.message, 'error');
  } finally {
    const btn = $('[data-act="runCompare"]');
    if (btn) { btn.disabled = false; btn.textContent = '按端口 ID 枚举并比较'; }
  }
}

function renderCompareResult() {
  if (cmp.issues) {
    return `<div class="alert error"><b>无法比较：</b><ul>${cmp.issues.map(i =>
      `<li><code>${esc(i.code)}</code> ${esc(i.message)}${i.details ? '<br>' + Object.entries(i.details).filter(([, v]) => v).map(([k, v]) => `${esc(k)}=[${esc(v)}]`).join('；') : ''}</li>`).join('')}</ul></div>`;
  }
  const r = cmp.result;
  if (!r) return '<p class="muted" style="margin-top:12px">尚未比较。选择两个版本后点击按钮。内置示例默认给出 <code>Top v1 vs v2</code> 的 0001 反例。</p>';

  if (r.equivalent) {
    return `
      <div class="vec-box eq">✓ EQUIVALENT 等价</div>
      <div class="alert ok">两个版本在全部 <b>${r.total}</b> 组输入上输出完全一致；<b>已检查输入数：${r.checked}</b>（${r.inputOrder.length} 个共同输入端口，2^${r.inputOrder.length}=${r.total}）。</div>
      ${inputOrderChips(r)}
      <div class="section-title">输出端口（按 ID 排序，全部一致）</div>
      <div class="bit-chips">${r.outputOrder.map(id => `<span class="bit-chip"><b>${esc(id)}</b> ${esc(r.outputNames[id] || '')}</span>`).join('')}</div>
    `;
  }
  const ce = r.counterexample, fd = r.firstDifference;
  return `
    <div class="vec-box diff">${esc(ce.vector)}</div>
    <div class="alert error">
      <b>不等价。</b>按输入端口 ID 字典序枚举，<code>${esc(ce.vector)}</code> 是<b>字典序最小</b>的反例（0&lt;1，首位为最小 ID 的端口）；枚举到第 <b>${r.checked}</b> 组时首次发现差异。
    </div>
    ${inputOrderChips(r, ce.assignment)}
    <div class="section-title">第一个不同输出（输出按 ID 排序）</div>
    <div class="alert warn">
      输出 <code>${esc(fd.outputId)}</code>（${esc(fd.outputName || '无显示名')}）：
      版本 A=${fd.valueA}，版本 B=${fd.valueB}。
    </div>
    <div class="section-title">层级实例路径（可展开）</div>
    ${renderPath(fd.path)}
    <details class="cone" open><summary>展开：版本 A（${esc(cmp.a)}）该输出的完整求值锥</summary><div class="cone-body">${coneHTML(fd.traceA)}</div></details>
    <details class="cone" open><summary>展开：版本 B（${esc(cmp.b)}）该输出的完整求值锥</summary><div class="cone-body">${coneHTML(fd.traceB)}</div></details>
  `;
}

function inputOrderChips(r, assignment) {
  return `<div class="bit-chips">${r.inputOrder.map((id, i) => {
    const bit = assignment ? assignment[id] : null;
    return `<span class="bit-chip ${bit === 1 ? 'one' : bit === 0 ? 'zero' : ''}" title="位序第 ${i + 1} 位">
      <b>${bit == null ? '·' : bit}</b> ${esc(id)}<span class="muted"> ${esc(r.inputNames[id] || '')}</span></span>`;
  }).join('')}</div>`;
}

function pathIcon(kind) {
  return ({ 'output-port': '◎', instance: '▣', gate: '⬢', 'input-port': '●', port: '◆' })[kind] || '•';
}
function renderPath(path) {
  if (!path) return '<p class="muted">无路径信息。</p>';
  const steps = path.steps || [];
  const d = path.divergent;
  return `<div class="path-chain">
    ${steps.map((s, i) => {
      const isFinal = i === steps.length - 1;
      const sub = [];
      sub.push(`<code>${esc(s.nodeId)}</code>`);
      if (s.portId && s.portId !== s.nodeId) sub.push(`端口 ${esc(s.portId)}`);
      if (s.bindingA || s.bindingB) sub.push(`<span class="badge ${s.bindingA === s.bindingB ? 'gray' : 'violet'}">A: ${esc(s.bindingA || '-')} ⇄ B: ${esc(s.bindingB || '-')}</span>`);
      if (s.gateKindA || s.gateKindB) sub.push(`<span class="badge gray">${esc(s.gateKindA || '?')} ⇄ ${esc(s.gateKindB || '?')}</span>`);
      return `<div class="path-step ${isFinal ? 'final' : ''}">
        <div class="path-dot">${pathIcon(s.kind)}</div>
        <div class="path-card">
          <div class="pc-title">${NODE_KIND_CN[s.kind] || s.kind}：${esc(s.label || s.nodeId)}</div>
          <div class="pc-sub">${sub.join('　')}</div>
          ${isFinal && d ? divergentCard(d) : ''}
        </div>
      </div>`;
    }).join('')}
  </div>`;
}

function divergentCard(d) {
  const pinTable = (pins) => pins && Object.keys(pins).length
    ? `<div class="pin-mini">${sortedKeys(pins).map(k => `${esc(k)}=${pins[k]}`).join('，')}</div>` : '';
  return `<div class="dual-values">
    <div class="dual-col a"><h4>版本 A 该节点</h4><span class="val-big ${d.valueA ? 'v1' : 'v0'}">${d.valueA}</span>${pinTable(d.pinValuesA)}</div>
    <div class="dual-col b"><h4>版本 B 该节点</h4><span class="val-big ${d.valueB ? 'v1' : 'v0'}">${d.valueB}</span>${pinTable(d.pinValuesB)}</div>
  </div>
  <div class="pc-sub" style="margin-top:6px">${esc(d.message)}</div>`;
}

function coneHTML(c, depth = 0) {
  if (!c) return '';
  const kids = [];
  if (c.drivers) for (const k of sortedKeys(c.drivers)) kids.push(c.drivers[k]);
  if (c.inner) kids.push(c.inner);
  const pins = c.pins && Object.keys(c.pins).length
    ? `<span class="pin-mini">${sortedKeys(c.pins).map(k => `${esc(k)}=${c.pins[k]}`).join(' ')}</span>` : '';
  const kind = c.nodeKind;
  return `<div class="cone-node ${esc(kind)}" style="margin-left:${Math.min(depth * 14, 120)}px">
    <div class="cone-line">
      <span class="cone-val ${c.value ? 'v1' : 'v0'}">${c.value}</span>
      <b>${NODE_KIND_CN[kind] || kind}</b>
      <span>${esc(c.label || c.nodeId)}</span>
      ${c.gateKind ? `<span class="badge gray">${esc(c.gateKind)}</span>` : ''}
      ${c.binding ? `<code>${esc(c.binding)}</code>` : ''}
      ${pins}
    </div>
    ${kids.map(k => coneHTML(k, depth + 1)).join('')}
  </div>`;
}

// ---------------- 仿真页 ----------------
function renderSim() {
  const v = draft();
  for (const p of v.ports.filter(p => p.dir === 'in')) {
    if (!(p.id in sim.inputs)) sim.inputs[p.id] = 0;
  }
  const inputs = v.ports.filter(p => p.dir === 'in');
  return `
    <div class="section-title">草稿仿真（Go 求值引擎）</div>
    <p class="muted">为当前模块草稿的输入端口设置布尔值，经层级实例展开求值；电路已通过无环校验。</p>
    <div class="sim-inputs">
      ${inputs.length ? inputs.map(p => `
        <div class="sim-row">
          <span class="sr-name"><code>${esc(p.id)}</code> ${esc(p.name || '')}</span>
          <button class="btn btn-sm sim-toggle ${sim.inputs[p.id] ? 'on' : ''}" data-act="toggleSim" data-id="${esc(p.id)}" type="button">${sim.inputs[p.id] ? '1' : '0'}</button>
        </div>`).join('') : '<p class="muted">该模块没有输入端口。</p>'}
    </div>
    <button class="btn btn-primary" data-act="runSim" type="button">求值</button>
    <div id="simResult">${renderSimResult()}</div>
  `;
}

async function runSim() {
  if (tab !== 'sim') return;
  const v = draft();
  for (const p of v.ports.filter(p => p.dir === 'in')) {
    if (!(p.id in sim.inputs)) sim.inputs[p.id] = 0;
  }
  const btn = $('[data-act="runSim"]');
  if (btn) { btn.disabled = true; btn.innerHTML = '<span class="spinner"></span> 求值中…'; }
  try {
    const res = await postJSON('/api/evaluate', { project: P, moduleId: curMod, versionId: 'draft', inputs: sim.inputs });
    if (!res.ok) { sim.result = { error: res.error || '求值失败' }; }
    else sim.result = res;
    sim.moduleId = curMod;
    if (tab === 'sim') renderRight();
  } catch (err) {
    sim.result = { error: err.message };
    if (tab === 'sim') renderRight();
  } finally {
    const b = $('[data-act="runSim"]');
    if (b) { b.disabled = false; b.textContent = '求值'; }
  }
}

function renderSimResult() {
  const r = sim.result;
  if (!r) return '<p class="muted" style="margin-top:10px">点击「求值」查看输出。</p>';
  if (r.error) return `<div class="alert error">${esc(r.error)}</div>`;
  const v = draft();
  const outPorts = v.ports.filter(p => p.dir === 'out');
  return `
    <div class="sim-outputs">
      ${outPorts.map(p => {
        const val = r.outputs[p.id] ?? 0;
        return `<div class="sim-out-chip ${val ? 'high' : 'low'}"><div class="so-name">${esc(p.name || p.id)}<br><code>${esc(p.id)}</code></div><div class="so-val">${val}</div></div>`;
      }).join('')}
    </div>
    ${outPorts.map(p => `<details class="cone"><summary>输出 ${esc(p.id)} 的层级求值轨迹</summary><div class="cone-body">${coneHTML(r.cones?.[p.id])}</div></details>`).join('')}
  `;
}

// ---------------- 检查页与问题横幅 ----------------
function setIssues(list) {
  issues = list || [];
  issueNodeIds = new Set(); issueWireIds = new Set();
  for (const i of issues) {
    if (i.node) issueNodeIds.add(i.node);
    if (i.wireId) issueWireIds.add(i.wireId);
  }
  bannerKind = issues.length ? 'issues' : 'ok';
  renderBanner();
}

async function runValidate() {
  const btn = $('[data-act="validate"]');
  if (btn) { btn.disabled = true; btn.textContent = '校验中…'; }
  try {
    const res = await postJSON('/api/validate', { project: P, moduleId: curMod });
    setIssues(res.issues || []);
    renderCanvas(); renderRight();
    if (!issues.length) toast('校验通过：连线完整、方向正确、无组合环', 'success');
    else toast(`校验发现 ${issues.length} 个问题`, 'error');
  } catch (err) { toast(err.message, 'error'); }
  finally {
    if (btn) { btn.disabled = false; btn.textContent = '全局校验'; }
  }
}

function renderBanner() {
  const b = $('#issueBanner');
  if (!bannerKind || !issues.length) {
    if (bannerKind === 'ok' && !issues.length) {
      b.className = 'issue-banner ok';
      b.innerHTML = '✅ 最近一次检查通过：所有输入恰接一线、方向正确、版本依赖图与电路均无环。';
    } else { b.className = 'issue-banner hidden'; b.innerHTML = ''; }
    return;
  }
  b.className = 'issue-banner';
  b.innerHTML = `<b>⛔ 检查未通过（${issues.length} 项）——换版/提交不会发生：</b>
    <ul>${issues.slice(0, 12).map(i => `<li><code>${esc(i.code)}</code> ${esc(i.message)}</li>`).join('')}${issues.length > 12 ? '<li>…</li>' : ''}</ul>`;
}

function renderCheck() {
  if (!issues.length && bannerKind !== 'ok') {
    return `<div class="section-title">全局检查</div>
      <p class="muted">检查当前草稿及其全部层级引用：端口/引脚解析、连线方向、每个输入恰接一条线（悬空）、版本依赖图无环、电路组合环、根输入 ≤12 位。</p>
      <button class="btn btn-primary" data-act="validate" type="button">运行全局校验</button>
      <div class="alert info" style="margin-top:14px">换版与提交动作内置同样的检查，并且是全有或全无的事务。</div>`;
  }
  return `<div class="section-title">全局检查结果</div>
    <button class="btn btn-sm" data-act="validate" type="button">重新校验</button>
    <div style="margin-top:10px">
      ${issues.length ? issues.map(i => `
        <div class="issue-item" data-act="locateIssue" data-node="${esc(i.node || '')}" data-kind="${issueKindOf(i.node)}">
          <div class="ii-code">${esc(i.code)}</div>
          <div>${esc(i.message)}</div>
          ${i.path && i.path.length ? `<div class="muted">路径：${i.path.map(esc).join(' → ')}</div>` : ''}
          ${i.node ? `<div class="muted">点击定位节点 ${esc(i.node)}</div>` : ''}
        </div>`).join('')
        : `<div class="alert ok">✅ 未发现问题。</div>`}
    </div>`;
}
function issueKindOf(nodeId) {
  if (!nodeId) return '';
  if (draft().ports.some(p => p.id === nodeId)) return 'port';
  if (draft().gates.some(g => g.id === nodeId)) return 'gate';
  if (draft().instances.some(i => i.id === nodeId)) return 'instance';
  return '';
}
$('#tabBody').addEventListener('click', (e) => {
  const item = e.target.closest('.issue-item');
  if (item && item.dataset.node) locateNode(item.dataset.kind || 'instance', item.dataset.node);
});

// ---------------- 顶栏 ----------------
$('#btnSave').addEventListener('click', async () => {
  const btn = $('#btnSave');
  btn.disabled = true; btn.textContent = '保存中…';
  try {
    const r = await fetch('/api/project', {
      method: 'PUT', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(P),
    });
    const j = await r.json();
    if (!r.ok || !j.ok) throw new Error(j.error || '保存失败');
    dirty = false; setSaveState('saved', '已保存到服务器 data/project.json');
    toast('项目已保存', 'success');
  } catch (err) { toast(err.message, 'error'); }
  finally { btn.disabled = false; btn.textContent = '保存项目'; }
});
$('#btnReset').addEventListener('click', async () => {
  if (!window.confirm('重置为内置课程示例？当前浏览器中的未保存修改将被替换。')) return;
  const r = await fetch('/api/seed');
  const j = await r.json();
  P = normalizeProject(j.project);
  curMod = P.rootModuleId; sel = null; tab = 'props';
  cmp.moduleId = P.rootModuleId; cmp.a = 'v1'; cmp.b = 'v2'; cmp.result = null; cmp.issues = null;
  sim.inputs = {}; sim.result = null;
  ui.switchMsg = null; ui.commitIssues = null;
  issues = []; issueNodeIds.clear(); issueWireIds.clear(); bannerKind = null;
  dirty = false; setSaveState('saved', '已加载内置示例');
  $$('.tab').forEach(b => b.classList.toggle('active', b.dataset.tab === 'props'));
  renderAll(); renderBanner();
  runCompare(true);
  toast('已重置为内置示例（Top：U_old@v1 与 U_new@v2）', 'success');
});

// ---------------- 总渲染与启动 ----------------
function renderAll() {
  renderSidebar();
  renderCanvas();
  renderRight();
  renderBanner();
}

async function init() {
  try {
    const r = await fetch('/api/project');
    P = normalizeProject(await r.json());
    if (!P || !P.modules) throw new Error('bad project');
  } catch (e) {
    const r = await fetch('/api/seed');
    const j = await r.json();
    P = normalizeProject(j.project);
  }
  curMod = P.rootModuleId || Object.keys(P.modules)[0];
  cmp.moduleId = curMod;
  const rootM = P.modules[curMod];
  cmp.a = rootM.versions[0]?.id || '';
  cmp.b = rootM.versions[rootM.versions.length - 1]?.id || '';
  setSaveState('saved', '已从 Go 服务加载工程');
  renderAll();
  // 启动即对根版本 v1/v2 做一次比较，结果在「比较」页直接可见。
  runCompare(true);
}

init();
